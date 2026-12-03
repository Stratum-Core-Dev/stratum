// STRATUM Beta Infrastructure Worker (api.stratum-core.com)
// Isolated from all other projects. Manages:
//   - Private R2 bucket FEEDBACK_BUCKET (stratum-feedback): opt-in user bug reports & sanitized diagnostics
//   - Public OTA R2 bucket RELEASES_BUCKET (stratum-releases): latest.json, changelog.json & release ZIP streaming

const MAX_FEEDBACK_BYTES = 2 * 1024 * 1024; // 2 MB cap per feedback submission
const CORS_HEADERS = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Methods": "GET, POST, PUT, OPTIONS",
  "Access-Control-Allow-Headers": "Content-Type, Authorization, X-Stratum-Admin, X-Stratum-Version"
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

      // ---- ADMIN: GET /v1/admin/feedback (List recent tickets for sync to Google Drive 20TB archive!) ----
      if (path === "/v1/admin/feedback" && request.method === "GET") {
        if (!isAdminAuthorized(request, env)) {
          return jsonResp({ ok: false, error: "unauthorized" }, 401);
        }
        const prefix = url.searchParams.get("prefix") || "";
        const limit = Math.min(200, Math.max(1, Number(url.searchParams.get("limit") || "100")));
        const listed = await env.FEEDBACK_BUCKET.list({ prefix, limit });
        const items = listed.objects.map(o => ({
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
        if (!key || key.includes("..")) {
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
