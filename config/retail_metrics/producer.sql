-- Retail settlement producer. PostgreSQL; install in public in a dedicated database.
-- Copyright (C) 2026 LIHUO. All rights reserved.
-- Licensed under the MIT License.
CREATE TABLE IF NOT EXISTS retail_metric_scopes (
    scope_id TEXT COLLATE "C" PRIMARY KEY,
    epoch TEXT NOT NULL CHECK (epoch <> ''),
    bucket_ns BIGINT NOT NULL CHECK (bucket_ns = 60000000000),
    first_bucket BIGINT NOT NULL CHECK (first_bucket >= 0),
    closed_before_bucket BIGINT NOT NULL CHECK (closed_before_bucket >= first_bucket),
    head_position BIGINT NOT NULL DEFAULT 0 CHECK (head_position >= 0)
);
CREATE TABLE IF NOT EXISTS retail_sales_facts (
    scope_id TEXT COLLATE "C" NOT NULL REFERENCES retail_metric_scopes(scope_id),
    bucket BIGINT NOT NULL CHECK (bucket >= 0),
    store_id BIGINT NOT NULL CHECK (store_id > 0),
    sale_id BIGINT NOT NULL CHECK (sale_id > 0),
    amount DOUBLE PRECISION NOT NULL CHECK (amount >= 0 AND amount < 'Infinity'::double precision),
    PRIMARY KEY (scope_id,bucket,store_id,sale_id)
);
CREATE TABLE IF NOT EXISTS retail_metric_buckets (
    scope_id TEXT COLLATE "C" NOT NULL REFERENCES retail_metric_scopes(scope_id),
    bucket BIGINT NOT NULL CHECK (bucket >= 0),
    row_count BIGINT NOT NULL CHECK (row_count >= 0),
    status TEXT NOT NULL CHECK (status IN ('pending','complete')),
    PRIMARY KEY (scope_id,bucket)
);
CREATE TABLE IF NOT EXISTS retail_metric_publications (
    scope_id TEXT COLLATE "C" NOT NULL REFERENCES retail_metric_scopes(scope_id),
    position BIGINT NOT NULL CHECK (position > 0),
    epoch TEXT NOT NULL,
    first_bucket BIGINT NOT NULL,
    closed_before_bucket BIGINT NOT NULL CHECK (closed_before_bucket >= first_bucket),
    status TEXT NOT NULL CHECK (status IN ('pending','committed','revoked')),
    PRIMARY KEY (scope_id,position)
);
CREATE OR REPLACE FUNCTION retail_guard_closed() RETURNS trigger LANGUAGE plpgsql AS $body$
DECLARE edge BIGINT;
BEGIN
    IF TG_OP <> 'INSERT' THEN
        SELECT closed_before_bucket INTO edge FROM retail_metric_scopes WHERE scope_id=OLD.scope_id FOR UPDATE;
        IF OLD.bucket < edge THEN RAISE EXCEPTION 'retail closed facts are immutable'; END IF;
    END IF;
    IF TG_OP <> 'DELETE' THEN
        IF TG_OP='UPDATE' AND NEW.scope_id <> OLD.scope_id THEN
            RAISE EXCEPTION 'retail fact scope cannot change';
        END IF;
        SELECT closed_before_bucket INTO edge FROM retail_metric_scopes WHERE scope_id=NEW.scope_id FOR UPDATE;
        IF NEW.bucket < edge THEN RAISE EXCEPTION 'retail closed facts are immutable'; END IF;
        RETURN NEW;
    END IF;
    RETURN OLD;
END $body$;
CREATE OR REPLACE TRIGGER retail_sales_closed BEFORE INSERT OR UPDATE OR DELETE ON retail_sales_facts
    FOR EACH ROW EXECUTE FUNCTION retail_guard_closed();
CREATE OR REPLACE TRIGGER retail_buckets_closed BEFORE INSERT OR UPDATE OR DELETE ON retail_metric_buckets
    FOR EACH ROW EXECUTE FUNCTION retail_guard_closed();
CREATE OR REPLACE FUNCTION retail_publish(selected TEXT, next_position BIGINT, closed BIGINT)
RETURNS void LANGUAGE plpgsql AS $body$
DECLARE s retail_metric_scopes%ROWTYPE; invalid BIGINT;
BEGIN
    SELECT * INTO STRICT s FROM retail_metric_scopes WHERE scope_id=selected FOR UPDATE;
    IF next_position <= s.head_position OR closed < s.closed_before_bucket THEN
        RAISE EXCEPTION 'retail publication must advance';
    END IF;
    SELECT COUNT(*) INTO invalid FROM generate_series(s.closed_before_bucket,closed-1) AS expected(bucket)
    LEFT JOIN retail_metric_buckets b ON b.scope_id=selected AND b.bucket=expected.bucket
    WHERE b.status IS DISTINCT FROM 'complete' OR b.row_count IS DISTINCT FROM
        (SELECT COUNT(*) FROM retail_sales_facts f WHERE f.scope_id=selected AND f.bucket=expected.bucket);
    IF invalid <> 0 THEN RAISE EXCEPTION 'retail incomplete settlement buckets'; END IF;
    INSERT INTO retail_metric_publications VALUES(selected,next_position,s.epoch,s.first_bucket,closed,'committed');
    UPDATE retail_metric_scopes SET closed_before_bucket=closed,head_position=next_position WHERE scope_id=selected;
END $body$;
