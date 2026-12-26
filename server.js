// Auth server for Clouder programs. No packages needed:  node server.js
const http = require("http");
const fs = require("fs");
const path = require("path");
const crypto = require("crypto");

const PORT = Number(process.env.PORT || 3000);
const HOST = process.env.HOST || "127.0.0.1"; // 0.0.0.0 = visible in the network
const DB = path.join(__dirname, "users.json");
const TOKEN_LIFE = 7 * 24 * 3600 * 1000;

const users = new Map(fs.existsSync(DB) ? Object.entries(JSON.parse(fs.readFileSync(DB, "utf8"))) : []);
const sessions = new Map(); // token -> { login, until }  (lost on restart)
const fails = new Map();    // ip+login -> { n, until }

function save() {
  fs.writeFileSync(DB + ".tmp", JSON.stringify(Object.fromEntries(users), null, 2));
  fs.renameSync(DB + ".tmp", DB);
}
const hash = (password, salt) => crypto.scryptSync(password, salt, 64);

function reply(res, status, data) {
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8" });
  res.end(JSON.stringify(data));
}
function readBody(req, limit = 100000) {
  return new Promise((resolve, reject) => {
    const parts = [];
    let size = 0;
    req.on("data", (c) => {
      size += c.length;
      if (size > limit) { reject(new Error("too big")); req.destroy(); }
      else parts.push(c);
    });
    req.on("end", () => {
      try {
        const data = JSON.parse(Buffer.concat(parts).toString("utf8") || "{}");
        if (!data || typeof data !== "object") throw new Error("not an object");
        resolve(data);
      } catch (e) { reject(e); }
    });
    req.on("error", reject);
  });
}
function newSession(login) {
  const token = crypto.randomBytes(32).toString("hex");
  sessions.set(token, { login, until: Date.now() + TOKEN_LIFE });
  return token;
}

const server = http.createServer(async (req, res) => {
  try {
    const route = req.method + " " + req.url.split("?")[0];

    if (route === "POST /api/register" || route === "POST /api/login") {
      const body = await readBody(req);
      const login = String(body.login || "").trim().toLowerCase();
      const password = String(body.password || "");
      if (!/^[a-z0-9_]{3,32}$/.test(login))
        return reply(res, 400, { error: "Логін: 3-32 символи (латиниця, цифри, _)" });
      if (password.length < 8 || password.length > 200)
        return reply(res, 400, { error: "Пароль має бути від 8 символів" });

      if (route === "POST /api/register") {
        if (users.has(login)) return reply(res, 409, { error: "Такий логін уже є" });
        const salt = crypto.randomBytes(16).toString("hex");
        users.set(login, { salt, hash: hash(password, salt).toString("hex"), data: {} });
        save();
        return reply(res, 201, { login, token: newSession(login) });
      }

      const key = req.socket.remoteAddress + " " + login;
      const f = fails.get(key);
      if (f && f.n >= 5 && f.until > Date.now())
        return reply(res, 429, { error: "Забагато спроб, зачекайте хвилину" });
      const user = users.get(login);
      const good = user && crypto.timingSafeEqual(hash(password, user.salt), Buffer.from(user.hash, "hex"));
      if (!good) {
        fails.set(key, { n: f && f.until > Date.now() ? f.n + 1 : 1, until: Date.now() + 60000 });
        return reply(res, 401, { error: "Неправильний логін або пароль" });
      }
      fails.delete(key);
      return reply(res, 200, { login, token: newSession(login) });
    }

    // everything below needs "Authorization: Bearer <token>"
    const token = (req.headers.authorization || "").replace(/^Bearer /, "");
    const s = sessions.get(token);
    if (!s || s.until < Date.now() || !users.has(s.login))
      return reply(res, 401, { error: "Увійдіть ще раз" });
    const user = users.get(s.login);

    if (route === "GET /api/me") return reply(res, 200, { login: s.login });
    if (route === "GET /api/data") return reply(res, 200, { data: user.data });
    if (route === "PUT /api/data") {
      user.data = await readBody(req);
      save();
      return reply(res, 200, { saved: true });
    }
    if (route === "POST /api/photo") {           // { data: Base64 of a jpg, png or webp }
      const body = await readBody(req, 15 * 1024 * 1024);
      const photo = Buffer.from(String(body.data || ""), "base64");
      const hex = photo.subarray(0, 12).toString("hex");
      const ext = hex.startsWith("ffd8ff") ? "jpg" : hex.startsWith("89504e470d0a1a0a") ? "png"
        : hex.startsWith("52494646") && hex.slice(16) === "57454250" ? "webp" : "";
      if (!ext) return reply(res, 415, { error: "Потрібне фото JPG, PNG або WEBP" });
      const folder = path.join(__dirname, "uploads");
      fs.mkdirSync(folder, { recursive: true });
      const name = crypto.randomBytes(16).toString("hex") + "." + ext;
      fs.writeFileSync(path.join(folder, name), photo);
      return reply(res, 201, { name, size: photo.length });
    }
    if (route === "POST /api/logout") {
      sessions.delete(token);
      return reply(res, 200, { bye: true });
    }
    reply(res, 404, { error: "Немає такої адреси" });
  } catch (e) {
    if (!res.headersSent) reply(res, 400, { error: "Поганий запит" });
  }
});

server.listen(PORT, HOST, () => console.log(`Server: http://${HOST}:${PORT}`));
