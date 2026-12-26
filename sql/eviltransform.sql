-- Explicit source and destination: DuckDB does not store the PG custom SRIDs.
-- Longitude/easting is always X; latitude/northing is always Y.
CREATE OR REPLACE MACRO ST_EvilTransform(geom, from_crs, to_crs) AS (
    CASE
        WHEN geom IS NULL OR from_crs IS NULL OR to_crs IS NULL THEN NULL
        WHEN __eviltransform_crs(CAST(from_crs AS VARCHAR)) = ''
          OR __eviltransform_crs(CAST(to_crs AS VARCHAR)) = '' THEN
            ST_GeomFromWKB(EvilTransformWKB(ST_AsWKB(geom), '', ''))
        WHEN __eviltransform_crs(CAST(from_crs AS VARCHAR)) = __eviltransform_crs(CAST(to_crs AS VARCHAR)) THEN geom
        WHEN __eviltransform_crs(CAST(from_crs AS VARCHAR)) IN ('EPSG:4326', 'GCJ02', 'BD09')
         AND __eviltransform_crs(CAST(to_crs AS VARCHAR)) IN ('EPSG:4326', 'GCJ02', 'BD09') THEN
            ST_GeomFromWKB(EvilTransformWKB(
                ST_AsWKB(geom),
                __eviltransform_crs(CAST(from_crs AS VARCHAR)),
                __eviltransform_crs(CAST(to_crs AS VARCHAR))))
        WHEN __eviltransform_crs(CAST(from_crs AS VARCHAR)) IN ('GCJ02', 'BD09') THEN
            ST_Transform(
                ST_GeomFromWKB(EvilTransformWKB(
                    ST_AsWKB(geom),
                    __eviltransform_crs(CAST(from_crs AS VARCHAR)),
                    'EPSG:4326')),
                'EPSG:4326', __eviltransform_crs(CAST(to_crs AS VARCHAR)), always_xy := true)
        WHEN __eviltransform_crs(CAST(to_crs AS VARCHAR)) IN ('GCJ02', 'BD09') THEN
            ST_GeomFromWKB(EvilTransformWKB(
                ST_AsWKB(ST_Transform(
                    geom,
                    __eviltransform_crs(CAST(from_crs AS VARCHAR)),
                    'EPSG:4326', always_xy := true)),
                'EPSG:4326', __eviltransform_crs(CAST(to_crs AS VARCHAR))))
        ELSE ST_Transform(
            geom,
            __eviltransform_crs(CAST(from_crs AS VARCHAR)),
            __eviltransform_crs(CAST(to_crs AS VARCHAR)),
            always_xy := true)
    END
);
