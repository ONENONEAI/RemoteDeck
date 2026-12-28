// RemoteDeck Alma-Style Zero-Knowledge E2EE Cloudflare Workers Relay
// - Host PC connects outbound via WSS 443 (/ws/e2ee?room=<sha256_hex>&role=host).
// - Phone opens https://<worker>/?room=<sha256_hex>#key=<aes256gcm_b64url>.
// - Fragment "#key=..." NEVER leaves the phone browser; Cloudflare only forwards opaque 0xEE AES-256-GCM ciphertext!
// - Built on Durable Object WebSocket Hibernation API so idle standby consumes 0 duration billing.

import UI_HTML from "./index.html";

const ROOM_RE = /^[0-9a-fA-F]{16,64}$/;

export default {
  async fetch(request, env) {
    const url = new URL(request.url);

    if (url.pathname === "/healthz") {
      return new Response(
        JSON.stringify({ status: "ok", relay: "alma-zero-knowledge-e2ee" }),
        { headers: { "Content-Type": "application/json; charset=utf-8" } }
      );
    }

    if (url.pathname === "/" || url.pathname === "/index.html") {
      return new Response(UI_HTML, {
        headers: {
          "Content-Type": "text/html; charset=utf-8",
          "Cache-Control": "no-store",
          "X-Content-Type-Options": "nosniff",
        },
      });
    }

    if (url.pathname === "/ws/e2ee") {
      const upgrade = request.headers.get("Upgrade") || "";
      if (upgrade.toLowerCase() !== "websocket") {
        return new Response("Expected WebSocket Upgrade", { status: 426 });
      }
      const room = (url.searchParams.get("room") || "").trim();
      const role = (url.searchParams.get("role") || "client").trim();
      if (!ROOM_RE.test(room) || (role !== "host" && role !== "client")) {
        return new Response("Invalid room or role", { status: 400 });
      }
      const id = env.RELAY_ROOMS.idFromName(room.toLowerCase());
      return env.RELAY_ROOMS.get(id).fetch(request);
    }

    return new Response("Not Found", { status: 404 });
  },
};

export class RelayRoom {
  constructor(ctx, env) {
    this.ctx = ctx;
    this.env = env;
  }

  async fetch(request) {
    const url = new URL(request.url);
    const role = url.searchParams.get("role") === "host" ? "host" : "client";

    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair);

    if (role === "host") {
      for (const old of this.ctx.getWebSockets("host")) {
        try { old.close(1012, "superseded"); } catch (_) {}
      }
    }

    this.ctx.acceptWebSocket(server, [role]);
    return new Response(null, { status: 101, webSocket: client });
  }

  async webSocketMessage(ws, message) {
    // Strictly forward opaque E2EE AES-256-GCM binary frames (0xEE magic header)
    if (!(message instanceof ArrayBuffer)) return;
    const u8 = new Uint8Array(message);
    if (u8.length < 30 || u8[0] !== 0xEE) return;

    const tags = this.ctx.getTags(ws);
    const targets = tags.includes("host")
      ? this.ctx.getWebSockets("client")
      : this.ctx.getWebSockets("host");

    for (const peer of targets) {
      try { peer.send(message); } catch (_) {}
    }
  }

  async webSocketClose(ws, code) {
    this._handleDisconnect(ws, code);
  }

  async webSocketError(ws) {
    this._handleDisconnect(ws, 1011);
  }

  _handleDisconnect(ws, code) {
    const tags = this.ctx.getTags(ws);
    try { ws.close(code || 1000, "closed"); } catch (_) {}

    if (tags.includes("client")) {
      const remaining = this.ctx.getWebSockets("client").filter((s) => s !== ws);
      if (remaining.length === 0) {
        const msg = JSON.stringify({ relay: "peer_left" });
        for (const h of this.ctx.getWebSockets("host")) {
          try { h.send(msg); } catch (_) {}
        }
      }
    }
  }
}
