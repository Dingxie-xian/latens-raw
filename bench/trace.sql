CREATE PERFETTO TABLE stages AS
SELECT slice.id, slice.name, slice.ts, slice.dur, thread.utid, thread.upid
FROM slice JOIN thread_track ON slice.track_id = thread_track.id
JOIN thread USING (utid)
WHERE slice.dur > 0 AND (
  slice.name GLOB 'Flash *' OR slice.name GLOB 'FIL Vulkan *'
  OR slice.name GLOB 'RAW audit *' OR slice.name = 'RawPipeline.singleToLinearRgb'
);

WITH busy AS (
  SELECT st.id, SUM(MIN(st.ts+st.dur, s.ts+s.dur) - MAX(st.ts, s.ts)) / 1e6 AS cpu_ms
  FROM stages st JOIN thread t USING(upid) JOIN sched s ON s.utid = t.utid
  WHERE s.dur > 0 AND s.ts < st.ts+st.dur AND st.ts < s.ts+s.dur
  GROUP BY st.id
), blocked AS (
  SELECT st.id, SUM(MIN(st.ts+st.dur, t.ts+t.dur) - MAX(st.ts, t.ts)) / 1e6 AS offcpu_ms
  FROM stages st JOIN thread_state t USING(utid)
  WHERE t.state != 'Running' AND t.dur > 0 AND t.ts < st.ts+st.dur AND st.ts < t.ts+t.dur
  GROUP BY st.id
)
SELECT st.name, COUNT(*) AS n, ROUND(PERCENTILE(st.dur/1e6, 50),3) AS wall_median_ms,
       ROUND(PERCENTILE(st.dur/1e6, 90),3) AS wall_p90_ms,
       ROUND(PERCENTILE(COALESCE(busy.cpu_ms, 0), 50),3) AS process_cpu_median_ms,
       ROUND(PERCENTILE(COALESCE(blocked.offcpu_ms, 0), 50),3) AS caller_offcpu_median_ms
FROM stages st LEFT JOIN busy USING (id) LEFT JOIN blocked USING (id)
GROUP BY st.name ORDER BY st.name;

SELECT process.name AS process, thread.name AS thread, thread.tid, sched.cpu,
       ROUND(SUM(sched.dur)/1e6,3) AS running_ms, COUNT(*) AS slices
FROM sched JOIN thread USING(utid) JOIN process USING(upid)
WHERE sched.dur>0 AND process.upid IN (SELECT upid FROM stages WHERE name GLOB 'Flash CPU RCD')
GROUP BY process.name, thread.name, thread.tid, sched.cpu
ORDER BY running_ms DESC;

SELECT ct.name, ROUND(MIN(c.value),0) AS min, ROUND(MAX(c.value),0) AS max, COUNT(*) AS samples
FROM counter c JOIN counter_track ct ON c.track_id=ct.id
WHERE ct.name GLOB '*freq*' GROUP BY ct.name;
