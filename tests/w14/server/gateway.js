/* W14 自建 API 中间件（网关层）
 * - 对外 HTTPS 0.0.0.0:8444（复用 tests/w11/certs 的 server.crt/server.key，SAN 192.168.43.130）
 * - 请求鉴权：Authorization: Bearer <token>（token 读本地 token.txt，不入库）
 * - 账号凭证：透传 X-Netease-Cookie -> Cookie 头给内层 NeteaseCloudMusicApi（127.0.0.1:13001）
 * - 测试辅助（T3）：POST /__test/expire_once {"enable":true} 后，下一次 /song/url/v1 返回的 url
 *   替换为网关 /stale_stream/<id>.mp3；该地址第 1 次请求返回 403（模拟直链过期），
 *   之后 302 跳真实 CDN 地址（供固件「过期重取直链续播」验证）。
 * 严禁打印 token 与 cookie 内容。 */
const fs = require('fs')
const path = require('path')
const http = require('http')
const https = require('https')
const express = require('express')
const { serveNcmApi } = require('NeteaseCloudMusicApi/server')

const ROOT = __dirname
const CERTS = path.resolve(ROOT, '../../w11/certs')
const TOKEN_FILE = path.join(ROOT, 'token.txt')
const PORT = Number(process.env.W14_PORT || 8444)
const INNER_PORT = 13001

if (!fs.existsSync(TOKEN_FILE)) {
  fs.writeFileSync(TOKEN_FILE, require('crypto').randomBytes(16).toString('hex'), { mode: 0o600 })
}
const TOKEN = fs.readFileSync(TOKEN_FILE, 'utf8').trim()

// 测试注入状态（内存）
let expireOnceArmed = false
const staleLinks = new Map() // songId -> { realUrl, hits }

// ---- W14 P1：响应瘦身（按固件实际解析字段做白名单裁剪）----
// 固件端在线解析只读取以下字段；网易原接口返回大量冗余字段（如 517KB 的歌单详情），
// 裁剪后 cJSON 解析时间与 PSRAM 峰值同步下降。未列出的接口原样透传。
function slimArtist (a) {
  if (!a || typeof a !== 'object') return a
  const o = { id: a.id, name: a.name }
  if (a.picUrl) o.picUrl = a.picUrl
  if (typeof a.musicSize === 'number') o.musicSize = a.musicSize
  if (typeof a.albumSize === 'number') o.albumSize = a.albumSize
  return o
}
function slimSong (s) {
  if (!s || typeof s !== 'object') return s
  const o = { id: s.id, name: s.name }
  const ar = Array.isArray(s.ar) ? s.ar : (Array.isArray(s.artists) ? s.artists : null)
  if (ar) o.ar = ar.slice(0, 2).map((x) => ({ id: x && x.id, name: x && x.name }))
  const al = (s.al && typeof s.al === 'object') ? s.al : ((s.album && typeof s.album === 'object') ? s.album : null)
  if (al) o.al = { name: al.name, picUrl: al.picUrl }
  if (typeof s.dt === 'number') o.dt = s.dt
  else if (typeof s.duration === 'number') o.dt = s.duration
  return o
}
function slimPlaylist (p) {
  if (!p || typeof p !== 'object') return p
  const o = { id: p.id, name: p.name, coverImgUrl: p.coverImgUrl || p.picUrl, trackCount: p.trackCount }
  if (typeof p.playCount === 'number') o.playCount = p.playCount
  if (p.creator && typeof p.creator === 'object') o.creator = { userId: p.creator.userId, nickname: p.creator.nickname }
  return o
}
function applySlim (pathname, j) {
  if (!j || typeof j !== 'object') return null
  const p = pathname || ''
  try {
    if (p === '/user/playlist' || p === '/top/playlist') {
      const out = { code: j.code }
      if (Array.isArray(j.playlist)) out.playlist = j.playlist.map(slimPlaylist)
      else if (Array.isArray(j.playlists)) out.playlists = j.playlists.map(slimPlaylist)
      else return null
      return out
    }
    if (p === '/playlist/track/all') {
      if (!Array.isArray(j.songs)) return null
      return { code: j.code, songs: j.songs.map(slimSong) }
    }
    if (p === '/playlist/detail') {
      if (!j.playlist || typeof j.playlist !== 'object') return null
      return { code: j.code, playlist: slimPlaylist(j.playlist) }
    }
    if (p === '/cloudsearch' || p === '/search') {
      if (!j.result || typeof j.result !== 'object') return null
      const r = j.result
      const out = {}
      if (Array.isArray(r.songs)) out.songs = r.songs.map(slimSong)
      if (Array.isArray(r.artists)) out.artists = r.artists.map(slimArtist)
      if (typeof r.songCount === 'number') out.songCount = r.songCount
      return { code: j.code, result: out }
    }
    if (p === '/personalized') {
      if (!Array.isArray(j.result)) return null
      return {
        code: j.code,
        result: j.result.map((x) => ({ id: x.id, name: x.name, picUrl: x.picUrl, trackCount: x.trackCount })),
      }
    }
    if (p === '/top/artists' || p === '/simi/artist') {
      if (!Array.isArray(j.artists)) return null
      return { code: j.code, artists: j.artists.map(slimArtist) }
    }
    if (p === '/artists') {
      if (!j.artist || typeof j.artist !== 'object') return null
      return {
        code: j.code,
        artist: slimArtist(j.artist),
        hotSongs: Array.isArray(j.hotSongs) ? j.hotSongs.map(slimSong) : [],
      }
    }
    if (p === '/artist/album') {
      if (!Array.isArray(j.hotAlbums)) return null
      return {
        code: j.code,
        hotAlbums: j.hotAlbums.map((x) => ({ name: x.name, picUrl: x.picUrl, publishTime: x.publishTime, size: x.size })),
      }
    }
    if (p === '/recommend/songs') {
      if (!j.data || !Array.isArray(j.data.dailySongs)) return null
      return { code: j.code, data: { dailySongs: j.data.dailySongs.map(slimSong) } }
    }
    if (p === '/song/detail') {
      if (!Array.isArray(j.songs)) return null
      return { code: j.code, songs: j.songs.map(slimSong) }
    }
    if (p === '/search/hot/detail') {
      if (!Array.isArray(j.data)) return null
      return { code: j.code, data: j.data.map((x) => ({ searchWord: x.searchWord, score: x.score, iconType: x.iconType })) }
    }
  } catch (e) { return null }
  return null
}
const innerAgent = new http.Agent({ keepAlive: true, keepAliveMsecs: 1000, maxSockets: 8 })

async function main() {
  await serveNcmApi({ port: INNER_PORT, host: '127.0.0.1', checkVersion: false })
  console.log(`[W14] inner NeteaseCloudMusicApi listening on http://127.0.0.1:${INNER_PORT}`)

  const app = express()

  // 鉴权（测试控制接口同样要求 token）
  app.use((req, res, next) => {
    const h = req.headers['authorization'] || ''
    if (h !== `Bearer ${TOKEN}`) {
      return res.status(401).json({ code: 401, message: 'Unauthorized: invalid token' })
    }
    next()
  })

  app.get('/__ping', (req, res) => res.json({ code: 200, msg: 'ok' }))

  // ---- W14 S1：健康检查（含上游探测，供设备端「网络诊断」区分网关/上游故障）----
  let healthCache = { t: 0, ok: false, latency: 0 }
  const probeStarted = { t: 0, waiters: [] }
  function probeUpstream() {
    const now = Date.now()
    const ttl = healthCache.ok ? 8000 : 2500
    if (now - healthCache.t < ttl) return Promise.resolve(healthCache)
    // 同一时刻只发一个探测，其余请求挂起等待
    return new Promise((resolve) => {
      probeStarted.waiters.push(resolve)
      if (probeStarted.t && now - probeStarted.t < 5000) return
      probeStarted.t = now
      const t0 = now
      const done = (ok) => {
        healthCache = { t: Date.now(), ok: !!ok, latency: Date.now() - t0 }
        probeStarted.t = 0
        const ws = probeStarted.waiters.splice(0)
        for (const w of ws) w(healthCache)
      }
      const req = http.get({ host: '127.0.0.1', port: INNER_PORT, path: '/search/hot/detail', timeout: 4000 }, (res) => {
        const chunks = []
        res.on('data', (c) => chunks.push(c))
        res.on('end', () => {
          let ok = false
          try {
            const j = JSON.parse(Buffer.concat(chunks).toString('utf8'))
            ok = j && j.code === 200
          } catch (e) { /* ignore */ }
          done(ok)
        })
      })
      req.on('timeout', () => req.destroy(new Error('timeout')))
      req.on('error', () => done(false))
    })
  }
  app.get('/__health', async (req, res) => {
    const up = await probeUpstream()
    res.json({
      code: 200,
      ok: true,
      upstream: up.ok,
      latency_ms: up.latency,
      server_time: Date.now(),
      version: 'w14-s1',
    })
  })

  // ---- W14 S1：封面/头像图片代理（仅允许网易云图片 CDN，设备只信网关一个 HTTPS 源）----
  const IMG_ALLOW = /^https:\/\/([a-z0-9-]+\.)*music\.126\.net\//
  const IMG_CACHE_MAX = 160
  const IMG_MAX_BYTES = 1536 * 1024
  const imgCache = new Map() // key -> { buf, type, t }
  function sendImg(res, rec) {
    res.set('Content-Type', rec.type || 'image/jpeg')
    res.set('Cache-Control', 'public, max-age=86400')
    res.set('Content-Length', String(rec.buf.length))
    res.status(200).end(rec.buf)
  }
  function fetchImg(target, redirects, cb) {
    const req = https.get(target, { timeout: 8000, headers: { 'User-Agent': 'Mozilla/5.0', 'Referer': 'https://music.163.com/' } }, (up) => {
      const sc = up.statusCode || 0
      if (sc >= 300 && sc < 400 && up.headers.location && redirects > 0) {
        up.resume()
        let loc = up.headers.location
        if (loc.startsWith('/')) loc = 'https://' + new URL(target).host + loc
        if (!IMG_ALLOW.test(loc)) return cb(new Error('redirect host not allowed'))
        return fetchImg(loc, redirects - 1, cb)
      }
      if (sc !== 200) { up.resume(); return cb(new Error('upstream status ' + sc)) }
      const chunks = []
      let size = 0
      let aborted = false
      up.on('data', (c) => {
        if (aborted) return
        size += c.length
        if (size > IMG_MAX_BYTES) { aborted = true; up.destroy(); return cb(new Error('image too large')) }
        chunks.push(c)
      })
      up.on('end', () => {
        if (aborted) return
        const buf = Buffer.concat(chunks)
        if (!buf.length) return cb(new Error('empty image'))
        cb(null, { buf, type: 'image/jpeg', t: Date.now() })
      })
      up.on('error', (e) => { if (!aborted) cb(e) })
    })
    req.on('timeout', () => req.destroy(new Error('image timeout')))
    req.on('error', (e) => cb(e))
  }
  app.get('/img', (req, res) => {
    const u = String(req.query.u || '')
    let s = Number(req.query.s || 200)
    if (!Number.isFinite(s)) s = 200
    s = Math.max(32, Math.min(640, Math.round(s)))
    if (!IMG_ALLOW.test(u)) return res.status(400).json({ code: 400, message: 'image host not allowed' })
    let target
    try {
      const parsed = new URL(u)
      // 网易图床部分源图是 PNG，?param= 不会转码（固件只解 JPEG）。
      // 统一用 imageView&thumbnail&type=jpeg 让图床转成 JPEG 返回。
      parsed.search = ''
      target = parsed.toString() + `?imageView&thumbnail=${s}y${s}&type=jpeg`
    } catch (e) {
      return res.status(400).json({ code: 400, message: 'bad image url' })
    }
    const hit = imgCache.get(target)
    if (hit) {
      imgCache.delete(target)
      imgCache.set(target, hit) // LRU 刷新
      return sendImg(res, hit)
    }
    fetchImg(target, 2, (err, rec) => {
      if (err) return res.status(502).json({ code: 502, message: 'image fetch failed: ' + err.message })
      imgCache.set(target, rec)
      while (imgCache.size > IMG_CACHE_MAX) imgCache.delete(imgCache.keys().next().value)
      sendImg(res, rec)
    })
  })

  // 强制 MP3 优先：走 song_url 模块，br=128000/192000（网易云按 VIP 权限尽量给 MP3）
  app.get('/song/url/mp3', async (req, res) => {
    try {
      const ncm = require('NeteaseCloudMusicApi')
      const ck = req.headers['x-netease-cookie'] || ''
      const r = await ncm.song_url({ id: String(req.query.id || ''), br: Number(req.query.br || 128000), cookie: ck })
      const body = r.body
      if (expireOnceArmed && body?.data?.[0]?.url) {
        const item = body.data[0]
        const sid = String(item.id || req.query.id || 'x')
        staleLinks.set(sid, { realUrl: item.url, hits: 0 })
        item.url = `https://192.168.43.130:${PORT}/stale_stream/${sid}.mp3`
        expireOnceArmed = false
        console.log(`[W14] injected expired url for song id=${sid}`)
      }
      return res.status(200).json(body)
    } catch (e) {
      return res.status(200).json({ code: -1, message: e.message })
    }
  })

  app.post('/__test/expire_once', express.json(), (req, res) => {
    expireOnceArmed = !!req.body?.enable
    console.log(`[W14] expire_once armed=${expireOnceArmed}`)
    res.json({ code: 200, armed: expireOnceArmed })
  })

  // 模拟过期直链：第 1 次 403，之后 302 到真实 CDN
  app.get('/stale_stream/:id.mp3', (req, res) => {
    const id = String(req.params.id)
    const rec = staleLinks.get(id)
    if (!rec) return res.status(404).end('no stale record')
    rec.hits += 1
    if (rec.hits === 1) {
      console.log(`[W14] stale_stream id=${id} hit#${rec.hits} -> 403 (expired simulation)`)
      return res.status(403).end('url expired')
    }
    console.log(`[W14] stale_stream id=${id} hit#${rec.hits} -> 302 real CDN`)
    res.redirect(302, rec.realUrl)
  })

  // 反向代理到内层 NCM API
  app.use((req, res) => {
    const isGet = req.method === 'GET'
    const bodyBuf = Buffer.concat([])
    let reqBody = null
    const forward = (buf) => {
      const headers = {}
      for (const [k, v] of Object.entries(req.headers)) {
        if (['host', 'authorization', 'x-netease-cookie', 'connection', 'content-length'].includes(k.toLowerCase())) continue
        headers[k] = v
      }
      const xck = req.headers['x-netease-cookie']
      if (xck) headers['cookie'] = xck
      if (buf && buf.length) headers['content-length'] = buf.length

      const preq = http.request({
        host: '127.0.0.1', port: INNER_PORT,
        path: req.url, method: req.method, headers,
        timeout: 12000,
        agent: innerAgent,   /* P1：内层长连接复用，避免每次请求重新建连 */
      }, (pres) => {
        const chunks = []
        pres.on('data', (c) => chunks.push(c))
        pres.on('end', () => {
          let out = Buffer.concat(chunks)
          // P1：响应瘦身（只对白名单接口生效；未命中则原样透传）
          try {
            const before = out.length
            const slim = applySlim(req.path, JSON.parse(out.toString('utf8')))
            if (slim) {
              out = Buffer.from(JSON.stringify(slim), 'utf8')
              console.log(`[W14] slim ${req.path} ${before}B -> ${out.length}B`)
            }
          } catch (e) { /* 非 JSON 或裁剪失败：原样透传 */ }
          // expire_once 注入：把直链替换成会过一次 403 的网关地址
          if (expireOnceArmed && req.url.startsWith('/song/url/mp3')) {
            try {
              const j = JSON.parse(out.toString('utf8'))
              const item = j?.data?.[0]
              if (item && item.url) {
                const sid = String(item.id || 'x')
                staleLinks.set(sid, { realUrl: item.url, hits: 0 })
                item.url = `https://192.168.43.130:${PORT}/stale_stream/${sid}.mp3`
                out = Buffer.from(JSON.stringify(j), 'utf8')
                expireOnceArmed = false
                pres.headers['content-type'] = 'application/json; charset=utf-8'
                delete pres.headers['content-length']
                pres.headers['content-length'] = out.length
                console.log(`[W14] injected expired url for song id=${sid}`)
              }
            } catch (e) { /* ignore */ }
          }
          // 扫码登录 803 时把上游 set-cookie 注入 JSON body.cookie（固件只解析 body.cookie）
          if (pres.headers['set-cookie'] && req.url.startsWith('/login/qr/check')) {
            try {
              const j = JSON.parse(out.toString('utf8'))
              const raw = Array.isArray(pres.headers['set-cookie']) ? pres.headers['set-cookie'] : [pres.headers['set-cookie']]
              const pairs = raw.map(s => String(s).split(';')[0]).filter(Boolean)
              if (pairs.length) j.cookie = (j.cookie ? j.cookie + '; ' : '') + pairs.join('; ')
              out = Buffer.from(JSON.stringify(j), 'utf8')
              delete pres.headers['content-length']
            } catch (e) { /* ignore */ }
          }
          const h = { ...pres.headers }
          delete h['set-cookie']
          if (out.length) h['content-length'] = out.length
          res.status(pres.statusCode || 200).set(h).send(out)
        })
      })
      preq.on('timeout', () => { preq.destroy(new Error('upstream timeout')) })
      preq.on('error', (e) => {
        res.status(502).json({ code: 502, message: 'upstream error: ' + e.message })
      })
      if (buf && buf.length) preq.write(buf)
      preq.end()
    }

    if (isGet) return forward(bodyBuf)
    const chunks = []
    req.on('data', (c) => chunks.push(c))
    req.on('end', () => forward(Buffer.concat(chunks)))
  })

  const srv = https.createServer({
    cert: fs.readFileSync(path.join(CERTS, 'server.crt')),
    key: fs.readFileSync(path.join(CERTS, 'server.key')),
  }, app)
  srv.keepAliveTimeout = 60000   /* P1：保持设备端 keep-alive 连接，默认 5s 太短会触发重连 */
  srv.headersTimeout = 65000
  srv.listen(PORT, '0.0.0.0', () => {
    console.log(`[W14] HTTPS API gateway listening on https://0.0.0.0:${PORT} (token auth enabled)`)
  })
}

main().catch((e) => { console.error('gateway fatal:', e); process.exit(1) })
