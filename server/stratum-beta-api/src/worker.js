// STRATUM Beta Infrastructure Worker (api.stratum-core.com)
// Isolated from all other projects. Manages:
//   - Private R2 bucket FEEDBACK_BUCKET (stratum-feedback): opt-in user bug reports & sanitized diagnostics
//   - Public OTA R2 bucket RELEASES_BUCKET (stratum-releases): latest.json, changelog.json & release ZIP streaming

const MAX_FEEDBACK_BYTES = 2 * 1024 * 1024; // 2 MB cap per feedback submission
const CORS_HEADERS = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Methods": "GET, POST, PUT, OPTIONS",
  "Access-Control-Allow-Headers": "Content-Type, Authorization, X-Stratum-Admin, X-Stratum-Version, X-Stratum-Probe"
};

function jsonResp(data, status = 200, extraHeaders = {}) {
  return new Response(JSON.stringify(data), {
    status,
    headers: {
      "Content-Type": "application/json; charset=utf-8",
      "Cache-Control": "no-store",
      ...CORS_HEADERS,
      ...extraHeaders
    }
  });
}

function timingSafeEqualStr(a, b) {
  if (typeof a !== "string" || typeof b !== "string") return false;
  const enc = new TextEncoder();
  const ab = enc.encode(a);
  const bb = enc.encode(b);
  if (ab.byteLength !== bb.byteLength || ab.byteLength === 0) return false;
  return crypto.subtle.timingSafeEqual(ab, bb);
}

function isAdminAuthorized(request, env) {
  if (!env.STRATUM_ADMIN_TOKEN) return false;
  const hdr = request.headers.get("X-Stratum-Admin") || "";
  const auth = request.headers.get("Authorization") || "";
  const bearer = auth.startsWith("Bearer ") ? auth.slice(7).trim() : "";
  const candidate = hdr.trim() || bearer;
  return timingSafeEqualStr(candidate, env.STRATUM_ADMIN_TOKEN);
}

function sanitizeSafeSegment(seg) {
  return String(seg || "").replace(/[^a-zA-Z0-9._-]/g, "");
}

function makeTicketId(nowIso) {
  const ymd = nowIso.slice(0, 10).replace(/-/g, "");
  const rand = crypto.randomUUID().replace(/-/g, "").slice(0, 6).toUpperCase();
  return `STR-${ymd}-${rand}`;
}

async function dailyAnonId(day, ip, salt) {
  const input = `${day}|${ip || "noip"}|${salt || "stratum"}`;
  const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(input));
  const bytes = new Uint8Array(digest);
  let hex = "";
  for (let i = 0; i < 6; i++) hex += bytes[i].toString(16).padStart(2, "0");
  return hex;
}

function extractRefererHost(request) {
  const raw = request.headers.get("Referer") || request.headers.get("Origin") || "";
  if (!raw) return "direct";
  try {
    const h = new URL(raw).hostname.toLowerCase();
    return sanitizeSafeSegment(h).slice(0, 48) || "direct";
  } catch {
    return "direct";
  }
}

function extractFileVersion(fileName) {
  const m = /(\d+\.\d+\.\d+(?:\.\d+)?)/.exec(String(fileName || ""));
  return m ? m[1] : "";
}

function isAutomatedCrawler(ua) {
  return /bot|crawl|spider|slurp|bingpreview|facebookexternalhit|whatsapp|telegrambot|discordbot|headlesschrome|lighthouse|pingdom|uptimerobot/i.test(ua || "");
}

async function recordReleaseTelemetry(request, env, fileName) {
  try {
    if (request.headers.get("X-Stratum-Probe") === "1") return;
    const ua = request.headers.get("User-Agent") || "";
    const xVer = (request.headers.get("X-Stratum-Version") || "").trim();
    const uaAppMatch = /^STRATUM\/([0-9]+\.[0-9]+(?:\.[0-9]+)?(?:-[a-zA-Z0-9.]+)?)/i.exec(ua);
    const isStratumApp = Boolean(xVer || uaAppMatch);
    const appVersion = sanitizeSafeSegment(xVer || (uaAppMatch ? uaAppMatch[1] : "")).slice(0, 24);
    const isBot = !isStratumApp && isAutomatedCrawler(ua);

    const nowIso = new Date().toISOString();
    const day = nowIso.slice(0, 10);
    const hms = nowIso.slice(11, 19).replace(/:/g, "");
    const cfCountry = (request.cf && request.cf.country) ? String(request.cf.country).slice(0, 8) : "XX";
    const clientIp = request.headers.get("CF-Connecting-IP") || "";
    const anon = await dailyAnonId(day, clientIp, env.STRATUM_ADMIN_TOKEN || "stratum");
    const refHost = extractRefererHost(request);

    if (fileName.endsWith(".exe") || fileName.endsWith(".zip")) {
      if (isBot) return;
      const rangeHdr = (request.headers.get("Range") || "").trim();
      if (rangeHdr && !/^bytes=0-/i.test(rangeHdr)) return;

      const kind = fileName.endsWith(".exe")
        ? "setup_exe"
        : (isStratumApp ? "ota_zip" : "portable_zip");
      const rand = crypto.randomUUID().replace(/-/g, "").slice(0, 6);
      const src = isStratumApp ? "stratum-ota" : refHost;
      const key = `_metrics/dl/${day}/${hms}-${rand}.json`;

      await env.FEEDBACK_BUCKET.put(key, "{}", {
        httpMetadata: { contentType: "application/json; charset=utf-8" },
        customMetadata: {
          ts: nowIso,
          day,
          kind,
          file: fileName.slice(0, 80),
          ver: extractFileVersion(fileName),
          country: cfCountry,
          anon,
          src
        }
      });
      console.log(JSON.stringify({ event: "release_download", kind, file: fileName, country: cfCountry, src }));
      return;
    }

    if (fileName === "latest.json") {
      if (isStratumApp) {
        const key = `_metrics/app/${day}/${anon}.json`;
        const existing = await env.FEEDBACK_BUCKET.head(key);
        const prevVer = existing && existing.customMetadata ? existing.customMetadata.ver : "";
        const nextVer = appVersion || "unknown";
        if (!existing || prevVer !== nextVer) {
          await env.FEEDBACK_BUCKET.put(key, "{}", {
            httpMetadata: { contentType: "application/json; charset=utf-8" },
            customMetadata: { ts: nowIso, day, ver: nextVer, country: cfCountry, anon }
          });
        }
      } else if (!isBot && (refHost.includes("stratum-core.com") || /Mozilla\/5\.0/i.test(ua))) {
        const key = `_metrics/site/${day}/${anon}.json`;
        const existing = await env.FEEDBACK_BUCKET.head(key);
        if (!existing) {
          await env.FEEDBACK_BUCKET.put(key, "{}", {
            httpMetadata: { contentType: "application/json; charset=utf-8" },
            customMetadata: { ts: nowIso, day, country: cfCountry, anon, ref: refHost }
          });
        }
      }
    }
  } catch (err) {
    console.error(JSON.stringify({ event: "telemetry_error", file: fileName, error: String(err && err.message || err) }));
  }
}

async function listAllObjects(bucket, prefix, includeMeta = true, maxPages = 10) {
  const out = [];
  let cursor = undefined;
  for (let page = 0; page < maxPages; page++) {
    const opts = { prefix, limit: 1000 };
    if (cursor) opts.cursor = cursor;
    if (includeMeta) opts.include = ["customMetadata"];
    const res = await bucket.list(opts);
    for (const o of res.objects) out.push(o);
    if (!res.truncated || !res.cursor) break;
    cursor = res.cursor;
  }
  return out;
}

function topEntries(mapObj, limit = 10, keyName = "key") {
  return Object.entries(mapObj)
    .sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0]))
    .slice(0, limit)
    .map(([k, count]) => ({ [keyName]: k, count }));
}

async function fetchGithubStatsCached(env, forceRefresh = false) {
  const cacheKey = "_metrics/cache/github.json";
  let cached = null;
  try {
    const obj = await env.FEEDBACK_BUCKET.get(cacheKey);
    if (obj) {
      cached = await obj.json();
      if (!forceRefresh && cached && cached.cachedAt) {
        const ageMs = Date.now() - Date.parse(cached.cachedAt);
        if (!isNaN(ageMs) && ageMs >= 0 && ageMs < 10 * 60 * 1000) {
          return cached;
        }
      }
    }
  } catch { /* ignore stale/missing cache */ }

  try {
    const ghHeaders = {
      "User-Agent": "STRATUM-Beta-API/1.0 (+https://stratum-core.com)",
      "Accept": "application/vnd.github+json"
    };
    const [repoRes, relRes] = await Promise.all([
      fetch("https://api.github.com/repos/Stratum-Core-Dev/stratum", { headers: ghHeaders }),
      fetch("https://api.github.com/repos/Stratum-Core-Dev/stratum/releases?per_page=15", { headers: ghHeaders })
    ]);
    if (!repoRes.ok || !relRes.ok) {
      if (cached) return { ...cached, stale: true };
      return { ok: false, error: `github_http_${repoRes.status}_${relRes.status}` };
    }
    const repo = await repoRes.json();
    const rels = await relRes.json();
    let totalAssetDownloads = 0;
    const releases = [];
    if (Array.isArray(rels)) {
      for (const r of rels) {
        let exe = 0, zip = 0;
        const assets = Array.isArray(r.assets) ? r.assets : [];
        for (const a of assets) {
          const name = String(a.name || "").toLowerCase();
          const cnt = Number(a.download_count || 0);
          if (name.endsWith(".exe")) exe += cnt;
          else if (name.endsWith(".zip")) zip += cnt;
        }
        const total = exe + zip;
        totalAssetDownloads += total;
        if (releases.length < 8) {
          releases.push({ tag: String(r.tag_name || ""), exe, zip, total });
        }
      }
    }
    const fresh = {
      ok: true,
      cachedAt: new Date().toISOString(),
      stars: Number(repo.stargazers_count || 0),
      forks: Number(repo.forks_count || 0),
      openIssues: Number(repo.open_issues_count || 0),
      totalAssetDownloads,
      latestTag: releases.length ? releases[0].tag : "",
      latestDownloads: releases.length ? releases[0].total : 0,
      releases
    };
    await env.FEEDBACK_BUCKET.put(cacheKey, JSON.stringify(fresh), {
      httpMetadata: { contentType: "application/json; charset=utf-8" }
    });
    return fresh;
  } catch (err) {
    if (cached) return { ...cached, stale: true };
    return { ok: false, error: String(err && err.message || err) };
  }
}

export default {
  async fetch(request, env, ctx) {
    if (request.method === "OPTIONS") {
      return new Response(null, { status: 204, headers: CORS_HEADERS });
    }

    const url = new URL(request.url);
    const path = url.pathname;

    try {
      // ---- GET /v1/health ----
      if (path === "/v1/health" && request.method === "GET") {
        return jsonResp({
          ok: true,
          service: "stratum-beta-api",
          host: url.host,
          time: new Date().toISOString()
        });
      }

      // ---- POST /v1/feedback (Public write-only endpoint into private stratum-feedback R2 bucket) ----
      if (path === "/v1/feedback" && request.method === "POST") {
        const lenHdr = Number(request.headers.get("Content-Length") || "0");
        if (lenHdr > MAX_FEEDBACK_BYTES) {
          return jsonResp({ ok: false, error: "payload_too_large" }, 413);
        }
        const rawBytes = await request.arrayBuffer();
        if (rawBytes.byteLength === 0 || rawBytes.byteLength > MAX_FEEDBACK_BYTES) {
          return jsonResp({ ok: false, error: "invalid_payload_size" }, 400);
        }

        let payload;
        try {
          payload = JSON.parse(new TextDecoder("utf-8").decode(rawBytes));
        } catch {
          return jsonResp({ ok: false, error: "invalid_json" }, 400);
        }
        if (!payload || typeof payload !== "object") {
          return jsonResp({ ok: false, error: "invalid_payload" }, 400);
        }

        const category = ["bug", "crash", "collection", "translation", "idea", "other"].includes(String(payload.category || "").toLowerCase())
          ? String(payload.category).toLowerCase()
          : "bug";
        const message = String(payload.message || "").trim().slice(0, 8000);
        if (message.length < 3) {
          return jsonResp({ ok: false, error: "message_too_short" }, 400);
        }

        const nowIso = new Date().toISOString();
        const dayPrefix = nowIso.slice(0, 10);
        const ticketId = makeTicketId(nowIso);
        const cfCountry = (request.cf && request.cf.country) ? String(request.cf.country) : "XX";

        const record = {
          ticketId,
          receivedAt: nowIso,
          country: cfCountry,
          category,
          stratumVersion: String(payload.stratumVersion || "unknown").slice(0, 48),
          language: String(payload.language || "unknown").slice(0, 16),
          gameTag: String(payload.gameTag || "").slice(0, 24),
          engineId: String(payload.engineId || "").slice(0, 32),
          gameVersion: String(payload.gameVersion || "").slice(0, 48),
          contact: String(payload.contact || "").trim().slice(0, 120),
          message,
          diagnosticsIncluded: Boolean(payload.diagnostics),
          diagnostics: payload.diagnostics || null
        };

        const key = `${dayPrefix}/${ticketId}.json`;
        await env.FEEDBACK_BUCKET.put(key, JSON.stringify(record, null, 2), {
          httpMetadata: { contentType: "application/json; charset=utf-8" },
          customMetadata: {
            ticketId,
            category,
            version: record.stratumVersion,
            engine: record.engineId
          }
        });

        console.log(JSON.stringify({
          event: "feedback_received",
          ticketId,
          category,
          version: record.stratumVersion,
          engine: record.engineId,
          bytes: rawBytes.byteLength
        }));

        return jsonResp({
          ok: true,
          ticketId,
          receivedAt: nowIso,
          key
        }, 201);
      }

      // ---- GET/HEAD /v1/releases/<channel>/<file> (Public OTA manifest + streaming EXE/ZIP/MP4 with HTTP 206 Range!) ----
      if (path.startsWith("/v1/releases/") && (request.method === "GET" || request.method === "HEAD")) {
        const rest = path.slice("/v1/releases/".length);
        const parts = rest.split("/").filter(Boolean);
        if (parts.length !== 2) {
          return jsonResp({ ok: false, error: "invalid_release_path" }, 400);
        }
        const channel = sanitizeSafeSegment(parts[0]);
        const fileName = sanitizeSafeSegment(parts[1]);
        if (!channel || !fileName || fileName.includes("..")) {
          return jsonResp({ ok: false, error: "invalid_release_path" }, 400);
        }

        const r2Key = `${channel}/${fileName}`;
        const isJson = fileName.endsWith(".json");
        const isExe  = fileName.endsWith(".exe");
        const isMp4  = fileName.endsWith(".mp4");
        const isWebm = fileName.endsWith(".webm");
        const isMedia = isMp4 || isWebm;

        const rangeHdr = request.headers.get("Range");
        if (request.method === "GET" && rangeHdr && isMedia) {
          const head = await env.RELEASES_BUCKET.head(r2Key);
          if (!head) return jsonResp({ ok: false, error: "not_found" }, 404);
          const total = head.size;
          const m = /^bytes=(\d*)-(\d*)$/i.exec(rangeHdr.trim());
          if (!m) {
            return new Response(null, { status: 416, headers: { ...CORS_HEADERS, "Content-Range": `bytes */${total}` } });
          }
          let start = m[1] ? Number(m[1]) : 0;
          let end   = m[2] ? Math.min(total - 1, Number(m[2])) : (total - 1);
          if (!m[1] && m[2]) {
            const suf = Number(m[2]);
            start = Math.max(0, total - suf);
            end = total - 1;
          }
          if (isNaN(start) || isNaN(end) || start > end || start >= total) {
            return new Response(null, { status: 416, headers: { ...CORS_HEADERS, "Content-Range": `bytes */${total}` } });
          }
          const length = end - start + 1;
          const obj = await env.RELEASES_BUCKET.get(r2Key, { range: { offset: start, length } });
          if (!obj) return jsonResp({ ok: false, error: "not_found" }, 404);
          const headers = new Headers(CORS_HEADERS);
          headers.set("Content-Type", isMp4 ? "video/mp4" : "video/webm");
          headers.set("Accept-Ranges", "bytes");
          headers.set("Content-Range", `bytes ${start}-${end}/${total}`);
          headers.set("Content-Length", String(length));
          headers.set("ETag", obj.httpEtag);
          headers.set("Cache-Control", "public, max-age=86400");
          return new Response(obj.body, { status: 206, headers });
        }

        const obj = request.method === "HEAD"
          ? await env.RELEASES_BUCKET.head(r2Key)
          : await env.RELEASES_BUCKET.get(r2Key);
        if (!obj) {
          return jsonResp({ ok: false, error: "not_found" }, 404);
        }

        if (request.method === "GET") {
          ctx.waitUntil(recordReleaseTelemetry(request, env, fileName));
        }

        const headers = new Headers(CORS_HEADERS);
        obj.writeHttpMetadata(headers);
        headers.set("ETag", obj.httpEtag);
        headers.set("Content-Length", String(obj.size));
        if (isJson) {
          headers.set("Content-Type", "application/json; charset=utf-8");
          headers.set("Cache-Control", "public, max-age=60");
        } else if (isMedia) {
          headers.set("Content-Type", isMp4 ? "video/mp4" : "video/webm");
          headers.set("Accept-Ranges", "bytes");
          headers.set("Cache-Control", "public, max-age=86400");
        } else {
          headers.set("Content-Type", isExe ? "application/vnd.microsoft.portable-executable" : "application/zip");
          headers.set("Content-Disposition", `attachment; filename="${fileName}"`);
          headers.set("Cache-Control", "public, max-age=86400, immutable");
        }
        return new Response(request.method === "HEAD" ? null : obj.body, { status: 200, headers });
      }

      // ---- ADMIN: PUT /v1/admin/releases/<channel>/<file> (Stream-upload release ZIP or latest.json/changelog.json) ----
      if (path.startsWith("/v1/admin/releases/") && request.method === "PUT") {
        if (!isAdminAuthorized(request, env)) {
          return jsonResp({ ok: false, error: "unauthorized" }, 401);
        }
        const rest = path.slice("/v1/admin/releases/".length);
        const parts = rest.split("/").filter(Boolean);
        if (parts.length !== 2) {
          return jsonResp({ ok: false, error: "invalid_release_path" }, 400);
        }
        const channel = sanitizeSafeSegment(parts[0]);
        const fileName = sanitizeSafeSegment(parts[1]);
        if (!channel || !fileName || fileName.includes("..")) {
          return jsonResp({ ok: false, error: "invalid_release_path" }, 400);
        }
        const r2Key = `${channel}/${fileName}`;
        const ct = request.headers.get("Content-Type") || (fileName.endsWith(".json") ? "application/json; charset=utf-8" : "application/zip");
        await env.RELEASES_BUCKET.put(r2Key, request.body, {
          httpMetadata: { contentType: ct }
        });
        const head = await env.RELEASES_BUCKET.head(r2Key);
        console.log(JSON.stringify({ event: "release_published", key: r2Key, size: head ? head.size : 0 }));
        return jsonResp({
          ok: true,
          key: r2Key,
          size: head ? head.size : 0,
          publicUrl: `https://${url.host}/v1/releases/${r2Key}`
        });
      }

      // ---- ADMIN: GET /v1/admin/stats (Live anonymous downloads, active STRATUM installs, site visits & GitHub stats) ----
      if (path === "/v1/admin/stats" && request.method === "GET") {
        if (!isAdminAuthorized(request, env)) {
          return jsonResp({ ok: false, error: "unauthorized" }, 401);
        }
        const forceGh = url.searchParams.get("forceGithub") === "1";
        const now = new Date();
        const today = now.toISOString().slice(0, 10);
        const d7 = new Date(now.getTime() - 6 * 86400000).toISOString().slice(0, 10);

        const [dlObjs, appObjs, siteObjs, fbObjs, latestObj, github] = await Promise.all([
          listAllObjects(env.FEEDBACK_BUCKET, "_metrics/dl/", true, 10),
          listAllObjects(env.FEEDBACK_BUCKET, "_metrics/app/", true, 10),
          listAllObjects(env.FEEDBACK_BUCKET, "_metrics/site/", true, 10),
          listAllObjects(env.FEEDBACK_BUCKET, "20", false, 5),
          env.RELEASES_BUCKET.get("beta/latest.json").then(o => o ? o.json() : null).catch(() => null),
          fetchGithubStatsCached(env, forceGh)
        ]);

        // Aggregate downloads
        let dlTotal = 0, dlToday = 0, dl7d = 0;
        let setupTotal = 0, setupToday = 0, otaTotal = 0, otaToday = 0, portableTotal = 0, portableToday = 0;
        const uniqDlToday = new Set(), uniqDl7d = new Set();
        const dlByDay = {}, dlByFile = {}, dlByCountry = {}, dlBySource = {};
        const recentDownloads = [];
        let firstDay = today;

        for (const o of dlObjs) {
          const m = o.customMetadata || {};
          const day = m.day || o.key.slice(12, 22) || today;
          const kind = m.kind || "unknown";
          const file = m.file || "unknown";
          const country = m.country || "XX";
          const src = m.src || "direct";
          const anon = m.anon || o.key;
          const ts = m.ts || (o.uploaded ? new Date(o.uploaded).toISOString() : "");

          if (day < firstDay) firstDay = day;
          dlTotal++;
          if (day === today) { dlToday++; uniqDlToday.add(anon); }
          if (day >= d7) { dl7d++; uniqDl7d.add(anon); }

          if (kind === "setup_exe") { setupTotal++; if (day === today) setupToday++; }
          else if (kind === "ota_zip") { otaTotal++; if (day === today) otaToday++; }
          else { portableTotal++; if (day === today) portableToday++; }

          if (!dlByDay[day]) dlByDay[day] = { day, total: 0, setup: 0, ota: 0, portable: 0 };
          dlByDay[day].total++;
          if (kind === "setup_exe") dlByDay[day].setup++;
          else if (kind === "ota_zip") dlByDay[day].ota++;
          else dlByDay[day].portable++;

          dlByFile[file] = (dlByFile[file] || 0) + 1;
          dlByCountry[country] = (dlByCountry[country] || 0) + 1;
          dlBySource[src] = (dlBySource[src] || 0) + 1;
          recentDownloads.push({ ts, kind, file, country, src });
        }
        recentDownloads.sort((a, b) => b.ts.localeCompare(a.ts));
        const dlByDayArr = Object.values(dlByDay).sort((a, b) => b.day.localeCompare(a.day)).slice(0, 14);

        // Aggregate active STRATUM desktop installs (from latest.json checks with STRATUM/ UA or X-Stratum-Version)
        let appToday = 0, app7d = 0;
        const appByVer = {}, appByCountry = {};
        const appDays = new Set();
        for (const o of appObjs) {
          const m = o.customMetadata || {};
          const day = m.day || o.key.slice(13, 23) || today;
          const ver = m.ver || "unknown";
          const country = m.country || "XX";
          if (day < firstDay) firstDay = day;
          appDays.add(day);
          if (day === today) appToday++;
          if (day >= d7) {
            app7d++;
            appByVer[ver] = (appByVer[ver] || 0) + 1;
            appByCountry[country] = (appByCountry[country] || 0) + 1;
          }
        }

        // Aggregate unique website visitors (stratum-core.com -> latest.json)
        let siteToday = 0, site7d = 0;
        const siteByCountry = {};
        for (const o of siteObjs) {
          const m = o.customMetadata || {};
          const day = m.day || o.key.slice(14, 24) || today;
          const country = m.country || "XX";
          if (day < firstDay) firstDay = day;
          if (day === today) siteToday++;
          if (day >= d7) {
            site7d++;
            siteByCountry[country] = (siteByCountry[country] || 0) + 1;
          }
        }

        return jsonResp({
          ok: true,
          generatedAt: now.toISOString(),
          trackingSince: firstDay,
          latestVersion: latestObj && latestObj.version ? String(latestObj.version) : "",
          downloads: {
            total: dlTotal,
            today: dlToday,
            last7d: dl7d,
            uniqueToday: uniqDlToday.size,
            unique7d: uniqDl7d.size,
            setupExeTotal: setupTotal,
            setupExeToday: setupToday,
            otaZipTotal: otaTotal,
            otaZipToday: otaToday,
            portableZipTotal: portableTotal,
            portableZipToday: portableToday,
            byDay: dlByDayArr,
            byFile: topEntries(dlByFile, 10, "file"),
            byCountry: topEntries(dlByCountry, 12, "country"),
            bySource: topEntries(dlBySource, 10, "source"),
            recent: recentDownloads.slice(0, 20)
          },
          activeApps: {
            today: appToday,
            last7d: app7d,
            totalAppDays: appObjs.length,
            activeDates: appDays.size,
            byVersion: topEntries(appByVer, 10, "ver"),
            byCountry: topEntries(appByCountry, 12, "country")
          },
          siteVisitors: {
            today: siteToday,
            last7d: site7d,
            totalVisitorDays: siteObjs.length,
            byCountry: topEntries(siteByCountry, 12, "country")
          },
          feedback: {
            totalObjects: fbObjs.length
          },
          github
        });
      }

      // ---- ADMIN: GET /v1/admin/feedback (List recent tickets for sync to Google Drive 20TB archive!) ----
      if (path === "/v1/admin/feedback" && request.method === "GET") {
        if (!isAdminAuthorized(request, env)) {
          return jsonResp({ ok: false, error: "unauthorized" }, 401);
        }
        const prefix = url.searchParams.get("prefix") || "";
        const limit = Math.min(200, Math.max(1, Number(url.searchParams.get("limit") || "100")));
        const listed = await env.FEEDBACK_BUCKET.list({ prefix, limit });
        const items = listed.objects
          .filter(o => !o.key.startsWith("_metrics/"))
          .map(o => ({
            key: o.key,
            size: o.size,
            uploaded: o.uploaded,
            customMetadata: o.customMetadata || {}
          }));
        return jsonResp({ ok: true, count: items.length, truncated: listed.truncated, items });
      }

      // ---- ADMIN: GET /v1/admin/feedback/<day>/<ticket>.json (Fetch single ticket body) ----
      if (path.startsWith("/v1/admin/feedback/") && request.method === "GET") {
        if (!isAdminAuthorized(request, env)) {
          return jsonResp({ ok: false, error: "unauthorized" }, 401);
        }
        const key = path.slice("/v1/admin/feedback/".length);
        if (!key || key.includes("..") || key.startsWith("_metrics/")) {
          return jsonResp({ ok: false, error: "invalid_key" }, 400);
        }
        const obj = await env.FEEDBACK_BUCKET.get(key);
        if (!obj) {
          return jsonResp({ ok: false, error: "not_found" }, 404);
        }
        return new Response(obj.body, {
          status: 200,
          headers: {
            "Content-Type": "application/json; charset=utf-8",
            "Cache-Control": "no-store",
            ...CORS_HEADERS
          }
        });
      }

      return jsonResp({ ok: false, error: "not_found" }, 404);
    } catch (err) {
      console.error(JSON.stringify({ event: "worker_error", path, error: String(err && err.message || err) }));
      return jsonResp({ ok: false, error: "internal_error" }, 500);
    }
  }
};
