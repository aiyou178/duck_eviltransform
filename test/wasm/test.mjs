import assert from 'node:assert/strict';
import { createReadStream } from 'node:fs';
import { readFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { createRequire } from 'node:module';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { build } from 'esbuild';
import { chromium } from 'playwright-core';

const platform = process.argv[2];
assert.ok(['wasm_eh', 'wasm_threads'].includes(platform), 'specify wasm_eh or wasm_threads');
const threaded = platform === 'wasm_threads';
const bundle = threaded ? 'threads' : 'base';
const engine = (process.env.DUCKDB_VERSION || 'v2.0.1').replace(/^v/, '');
const packages = { '2.0.0': 'duckdb-wasm-2-0-0', '2.0.1': '@duckdb/duckdb-wasm' };
assert.ok(Object.hasOwn(packages, engine), `unknown DuckDB-Wasm test engine ${engine}`);

const here = dirname(fileURLToPath(import.meta.url));
const root = join(here, '../..');
const cmakeText = await readFile(join(root, 'CMakeLists.txt'), 'utf8');
const versionMatch = cmakeText.match(/project\(duck_eviltransform\s+VERSION\s+([0-9.]+)/);
assert.ok(versionMatch, 'could not read project version from CMakeLists.txt');
const version = versionMatch[1];

const dist = dirname(createRequire(import.meta.url).resolve(packages[engine]));
const extension = 'eviltransform.duckdb_extension.wasm';
const artifact = process.env.EVILTRANSFORM_WASM_EXTENSION ||
  join(root, 'build', platform, 'extension/eviltransform', extension);
const extensionBytes = await readFile(artifact);
assert.ok(WebAssembly.validate(extensionBytes), 'eviltransform Wasm module failed WebAssembly.validate');

const spatialUrl = `https://extensions.duckdb.org/v${engine}/${platform}/spatial.duckdb_extension.wasm`;
let spatialBytes = null;
async function loadSpatialBytes() {
  if (spatialBytes) return spatialBytes;
  for (let attempt = 0; attempt < 4; attempt += 1) {
    const response = await fetch(spatialUrl, {
      headers: { 'User-Agent': 'duck-eviltransform-wasm-test' },
    });
    if (response.ok) {
      spatialBytes = Buffer.from(await response.arrayBuffer());
      return spatialBytes;
    }
    if (attempt === 3) {
      throw new Error(`Failed to fetch ${spatialUrl}: HTTP ${response.status}`);
    }
    await new Promise(resolve => setTimeout(resolve, 1000 * (2 ** attempt)));
  }
}

const api = await build({
  stdin: { contents: `export * from ${JSON.stringify(packages[engine])}`, resolveDir: here },
  bundle: true, format: 'iife', globalName: 'duckdb', write: false,
});
const assets = new Set([`duckdb-${bundle}.wasm`, `duckdb-browser-${bundle}.worker.js`]);
if (threaded) assets.add('duckdb-browser-threads.pthread.worker.js');

let fetchedEviltransform = false;
let fetchedSpatial = false;
const server = createServer(async (req, res) => {
  try {
    const path = new URL(req.url, 'http://localhost').pathname;
    res.setHeader('Cross-Origin-Opener-Policy', 'same-origin');
    res.setHeader('Cross-Origin-Embedder-Policy', 'require-corp');
    res.setHeader('Cross-Origin-Resource-Policy', 'same-origin');
    if (path === '/') {
      res.setHeader('Content-Type', 'text/html');
      res.end('<script src="/api.js"></script>');
    } else if (path === '/api.js') {
      res.setHeader('Content-Type', 'text/javascript');
      res.end(api.outputFiles[0].contents);
    } else if (assets.has(path.slice(1))) {
      res.setHeader('Content-Type', path.endsWith('.wasm') ? 'application/wasm' : 'text/javascript');
      createReadStream(join(dist, path.slice(1))).pipe(res);
    } else if (path === `/repository/v${engine}/${platform}/${extension}`) {
      fetchedEviltransform = true;
      res.setHeader('Content-Type', 'application/wasm');
      res.end(extensionBytes);
    } else if (path === `/repository/v${engine}/${platform}/spatial.duckdb_extension.wasm`) {
      fetchedSpatial = true;
      const bytes = await loadSpatialBytes();
      res.setHeader('Content-Type', 'application/wasm');
      res.end(bytes);
    } else if (path === '/favicon.ico') {
      res.writeHead(204).end();
    } else {
      res.writeHead(404).end();
    }
  } catch (error) {
    res.writeHead(500).end(String(error));
  }
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));

function assertClose(actual, expected, tolerance, label) {
  assert.ok(
    Math.abs(actual - expected) <= tolerance,
    `${label}: expected ${expected} +/- ${tolerance}, got ${actual}`,
  );
}

let browser;
let stage = 'starting Chromium';
const deadline = setTimeout(() => {
  console.error(`Timed out ${stage} on DuckDB ${engine} ${platform}`);
  void browser?.close();
}, 180_000);

try {
  browser = await chromium.launch({ executablePath: process.env.CHROME_PATH });
  const page = await browser.newPage();
  page.on('pageerror', error => console.error('Browser error', error));
  page.on('console', msg => {
    if (msg.type() === 'error') console.error(msg.text());
  });
  await page.goto(`http://127.0.0.1:${server.address().port}/`);
  stage = 'opening DuckDB';
  await page.evaluate(async ({ bundle, threaded }) => {
    const url = path => new URL(path, location.href).href;
    const worker = new Worker(url(`duckdb-browser-${bundle}.worker.js`));
    const db = new duckdb.AsyncDuckDB(new duckdb.VoidLogger(), worker);
    await db.instantiate(
      url(`duckdb-${bundle}.wasm`),
      threaded ? url('duckdb-browser-threads.pthread.worker.js') : null,
    );
    await db.open({
      allowUnsignedExtensions: true,
      extensionRepository: url('/repository'),
      maximumThreads: threaded ? 4 : 1,
    });
    const connection = await db.connect();
    const toPlain = v => {
      if (v == null || typeof v !== 'object') return v;
      if (typeof v.toArray === 'function') return Array.from(v.toArray(), toPlain);
      if (ArrayBuffer.isView(v)) return Array.from(v);
      if (Array.isArray(v)) return v.map(toPlain);
      return Object.fromEntries(Object.entries(v).map(([k, val]) => [k, toPlain(val)]));
    };
    window.query = async sql => (await connection.query(sql)).toArray().map(row => toPlain(row.toJSON()));
  }, { bundle, threaded });

  const query = sql => {
    stage = `running ${sql.trim().slice(0, 100)}`;
    return page.evaluate(sql => window.query(sql), sql);
  };

  assert.deepEqual(await query('PRAGMA platform'), [{ platform }]);
  assert.deepEqual(await query('SELECT version() AS engine'), [{ engine: `v${engine}` }]);
  if (threaded) {
    assert.ok((await query("SELECT current_setting('threads')::INT AS n"))[0].n > 1);
  }

  // Loading eviltransform before spatial must fail cleanly (exercises C++ exceptions in Wasm).
  await query('INSTALL eviltransform');
  await assert.rejects(query('LOAD eviltransform'), /LOAD spatial/i);

  await query('INSTALL spatial');
  await query('LOAD spatial');
  await query('LOAD eviltransform');
  assert.ok(fetchedSpatial, 'DuckDB must load spatial from the test repository');
  assert.ok(fetchedEviltransform, 'DuckDB must load eviltransform from the test repository');
  assert.deepEqual(
    await query(`SELECT extension_version, loaded FROM duckdb_extensions()
                 WHERE extension_name='eviltransform' AND loaded`),
    [{ extension_version: version, loaded: true }],
  );

  // All six custom CRS paths on Beijing.
  const beijing = [116.404, 39.915];
  const gcjBeijing = [116.41024449916938, 39.91640428150164];
  const bdFromGcj = [116.41036949371029, 39.92133699351021];
  const bdBeijing = [116.41662724378733, 39.922699552216216];
  const paths = [
    ['WGS84', 'GCJ02', beijing, gcjBeijing, 1e-6],
    ['GCJ02', 'WGS84', gcjBeijing, beijing, 3e-5],
    ['GCJ02', 'BD09', beijing, bdFromGcj, 1e-6],
    ['BD09', 'GCJ02', bdFromGcj, beijing, 1e-6],
    ['WGS84', 'BD09', beijing, bdBeijing, 3e-5],
    ['BD09', 'WGS84', bdBeijing, beijing, 3e-5],
  ];
  for (const [src, dst, [x, y], [ex, ey], tol] of paths) {
    const [row] = await query(
      `SELECT ST_X(g) AS x, ST_Y(g) AS y
       FROM (SELECT ST_EvilTransform(ST_Point(${x}, ${y}), '${src}', '${dst}') AS g)`,
    );
    assertClose(row.x, ex, tol, `${src}->${dst} x`);
    assertClose(row.y, ey, tol, `${src}->${dst} y`);
  }

  // Region boundaries: Seoul and Hanoi unchanged; Hong Kong, Macau, Taiwan shifted.
  const [bounds] = await query(`
    SELECT
      ST_X(ST_EvilTransform(ST_Point(126.978, 37.5665), 'WGS84', 'BD09')) = 126.978 AS seoul_same,
      ST_X(ST_EvilTransform(ST_Point(105.8542, 21.0285), 'WGS84', 'GCJ02')) = 105.8542 AS hanoi_same,
      ST_X(ST_EvilTransform(ST_Point(114.1694, 22.3193), 'WGS84', 'GCJ02')) <> 114.1694 AS hk_shifted,
      ST_X(ST_EvilTransform(ST_Point(113.5439, 22.1987), 'WGS84', 'GCJ02')) <> 113.5439 AS macau_shifted,
      ST_X(ST_EvilTransform(ST_Point(121.5654, 25.0330), 'WGS84', 'GCJ02')) <> 121.5654 AS taipei_shifted,
      ST_Z(ST_EvilTransform(ST_GeomFromText('POINT Z (116.404 39.915 42.5)'), 'WGS84', 'GCJ02')) = 42.5 AS z_preserved,
      ST_EvilTransform(NULL::GEOMETRY, 'WGS84', 'GCJ02') IS NULL AS null_geom
  `);
  assert.deepEqual(bounds, {
    seoul_same: true,
    hanoi_same: true,
    hk_shifted: true,
    macau_shifted: true,
    taipei_shifted: true,
    z_preserved: true,
    null_geom: true,
  });

  // Delegation to spatial ST_Transform (Web Mercator <-> BD09 round-trip).
  const [proj] = await query(`
    WITH m AS (
      SELECT ST_EvilTransform(ST_Point(116.404, 39.915), 'WGS84', 3857) AS merc
    )
    SELECT ST_X(g) AS x, ST_Y(g) AS y
    FROM (SELECT ST_EvilTransform(merc, 3857, 'BD09') AS g FROM m)
  `);
  assertClose(proj.x, bdBeijing[0], 3e-5, '3857->BD09 x');
  assertClose(proj.y, bdBeijing[1], 3e-5, '3857->BD09 y');

  // Multi-row-group vectorized transform (exercises parallel execution on wasm_threads).
  const [batch] = await query(`
    CREATE TABLE pts AS
    SELECT CASE WHEN i % 2 = 0 THEN ST_Point(116.404, 39.915) ELSE ST_Point(126.978, 37.5665) END AS g
    FROM range(10000) t(i);
    SELECT count(*) FILTER (WHERE abs(ST_X(ST_EvilTransform(g, 'WGS84', 'GCJ02')) - ${gcjBeijing[0]}) < 1e-6)::INT AS in_cn,
           count(*) FILTER (WHERE ST_X(ST_EvilTransform(g, 'WGS84', 'GCJ02')) = 126.978)::INT AS out_cn
    FROM pts;
  `);
  assert.deepEqual(batch, { in_cn: 5000, out_cn: 5000 });

  // Jenks scalar, variance tree outlier handling, and multi-row-group parallel aggregate combine.
  const [jenks] = await query(`
    SELECT
      ST_JenksBins([1, 2, 3, 10, 11, 12], 2) AS upper_bins,
      ST_JenksBins([1, 2, 3, 10, 11, 12], 2, true) AS lower_bins,
      ST_JenksBins([-1e16, 1, 2, 3, 10, 11, 12, 1e16], 4)[2:3] AS outlier_mid
  `);
  assert.deepEqual(Array.from(jenks.upper_bins), [3, 12]);
  assert.deepEqual(Array.from(jenks.lower_bins), [1, 10]);
  assert.deepEqual(Array.from(jenks.outlier_mid), [3, 12]);

  const [agg] = await query(`
    SELECT ST_JenksBinsAgg([1, 2, 3, 10, 11, 12][i % 6 + 1]::DOUBLE, 2) AS bins
    FROM range(200000) t(i)
  `);
  assert.deepEqual(Array.from(agg.bins), [3, 12]);

  // C++ error paths inside Wasm side module.
  await assert.rejects(query("SELECT ST_EvilTransform(ST_Point(120, 30), '', 'GCJ02')"), /CRS must not be empty/i);
  await assert.rejects(query("SELECT EvilTransformWKB('\\x01\\x01'::BLOB, 'WGS84', 'GCJ02')"), /Truncated WKB/i);
  await assert.rejects(query('SELECT ST_JenksBins([1, 2], 0)'), /greater than or equal to 1/i);
  await assert.rejects(query("SELECT ST_JenksBins([1, 'NaN'::DOUBLE], 2)"), /finite/i);

  console.log(`DuckDB v${engine} ${platform}: eviltransform ${version} Wasm suite passed`);
} finally {
  clearTimeout(deadline);
  await browser?.close();
  server.close();
}
