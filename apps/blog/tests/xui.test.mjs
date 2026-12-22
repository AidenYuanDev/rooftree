// The x-ui panel's clients on the admin's proxy page and the home profiles at /sub/<subId>/<profile>,
// against a fake of the panel: its API answers the lists to its token only, its subscription server
// /json/ and /clash/ of the subIds it knows. Every request to it is recorded, to see the blog only
// reads.

import assert from 'node:assert/strict'
import { createServer } from 'node:http'
import { after, before, describe, test } from 'node:test'
import { adminPassword, baseUrl, Client, lastMailTo, startServer, totp } from './server.mjs'

const fakePort = 18191
const fakeUrl = `http://127.0.0.1:${fakePort}`
const token = 'xui test token'

const homeSubId = 'homesub0123456789'
const otherSubId = 'othersub0123456789'
const offSubId = 'offsub0123456789'
const clients = [
  { email: 'me', comment: 'my devices', subId: homeSubId, enable: true, totalGB: 0, expiryTime: 0, inboundIds: [1, 28], traffic: { up: 10, down: 20, lastOnline: 1797868384016 } },
  { email: 'friend', comment: '', subId: otherSubId, enable: true, totalGB: 107374182400, expiryTime: 1800000000000, inboundIds: [1], traffic: { up: 1, down: 2, lastOnline: 0 } },
  { email: 'off', comment: '', subId: offSubId, enable: false, totalGB: 0, expiryTime: 0, inboundIds: [28], traffic: { up: 0, down: 0, lastOnline: 0 } },
]
const inbounds = [
  { id: 1, remark: 'Seoul-vless', protocol: 'vless', port: 443, enable: true, settings: { clients: 'secret' } },
  { id: 28, remark: 'Home-reality', protocol: 'vless', port: 39444, nodeId: 2, enable: true, settings: { clients: 'secret' } },
]
const nodes = [{ id: 2, name: 'home', address: 'home.example.com' }]

// The panel's /json/ outbound and /clash/ proxy of the home inbound
const homeOutbound = {
  protocol: 'vless',
  tag: 'proxy',
  settings: { address: 'home.example.com', port: 39444, id: 'uuid-of-me', encryption: 'none', flow: 'xtls-rprx-vision', level: 8 },
  streamSettings: { network: 'tcp', security: 'reality', realitySettings: { serverName: 'www.microsoft.com', publicKey: 'pbk', shortId: 'sid', fingerprint: 'chrome' } },
}
const jsonSubscription = [
  { remarks: 'Seoul-vless', outbounds: [{ protocol: 'vless', tag: 'proxy', settings: { address: 'seoul.example.com' } }] },
  {
    remarks: 'Home-reality',
    outbounds: [homeOutbound, { protocol: 'freedom', tag: 'direct' }, { protocol: 'blackhole', tag: 'block' }],
    policy: { levels: { 8: { uplinkOnly: 1, downlinkOnly: 1 } } },
  },
]
const clashSubscription = `proxies:
  - name: Seoul-vless
    type: vless
    server: seoul.example.com
    port: 443
  - name: Home-reality
    type: vless
    server: home.example.com
    port: 39444
    uuid: uuid-of-me
    flow: xtls-rprx-vision
    tls: true
    servername: www.microsoft.com
    reality-opts:
      public-key: pbk
      short-id: sid
      support-x25519mlkem768: true
proxy-groups:
  - name: PROXY
    type: select
    proxies: [Seoul-vless, Home-reality]
rules:
  - MATCH,PROXY
`

const requests = []
let fake
let server
let admin

function startFake() {
  fake = createServer((request, response) => {
    const url = new URL(request.url, fakeUrl)
    requests.push({ method: request.method, path: url.pathname, authorization: request.headers.authorization })
    const send = (status, type, body) => {
      response.writeHead(status, { 'Content-Type': type })
      response.end(body)
    }
    const ok = (obj) => send(200, 'application/json', JSON.stringify({ success: true, msg: '', obj }))

    if (url.pathname.startsWith('/panel/panel/api/')) {
      if (request.headers.authorization !== `Bearer ${token}`)
        return send(404, 'text/plain', '')
      switch (url.pathname.slice('/panel/panel/api'.length)) {
        case '/clients/list': return ok(clients)
        case '/inbounds/list/slim': return ok(inbounds)
        case '/nodes/list': return ok(nodes)
      }
      return send(404, 'text/plain', '')
    }
    const [, kind, subId] = url.pathname.split('/')
    if (![homeSubId, otherSubId, offSubId].includes(subId))
      return send(404, 'text/plain', '')
    if (kind === 'json')
      return send(200, 'application/json', JSON.stringify(jsonSubscription))
    if (kind === 'clash')
      return send(200, 'text/yaml', clashSubscription)
    send(404, 'text/plain', '')
  })
  return new Promise((resolve) => fake.listen(fakePort, '127.0.0.1', resolve))
}

const stopFake = () => new Promise((resolve) => fake.close(resolve))

// A profile, as its client fetches it: no cookie, no JSON parsed
const profile = async (subId, name) => {
  const response = await fetch(`${baseUrl}/sub/${subId}/${name}`)
  return { status: response.status, type: response.headers.get('content-type'), text: await response.text(), headers: response.headers }
}

before(async () => {
  await startFake()
  Object.assign(process.env, {
    ROOFTREE_BLOG_XUI_APIURL: `${fakeUrl}/panel/`,
    ROOFTREE_BLOG_XUI_APITOKEN: token,
    ROOFTREE_BLOG_XUI_SUBURL: fakeUrl,
    ROOFTREE_BLOG_XUI_CACHELIFETIME: '1',
  })
  server = await startServer()
  admin = new Client()
  const login = await admin.post('/api/auth/login', { login: 'author', password: adminPassword, totp: totp(server.adminTotpSecret) })
  assert.equal(login.status, 200)
})

after(async () => {
  if (process.exitCode && server)
    console.log(server.log.join(''))
  await server?.stop()
  await stopFake().catch(() => {})
  for (const name of ['APIURL', 'APITOKEN', 'SUBURL', 'CACHELIFETIME'])
    delete process.env[`ROOFTREE_BLOG_XUI_${name}`]
})

describe('the proxy page', () => {
  test('lists the clients with their inbounds, nodes, traffic and links', async () => {
    const { status, json } = await admin.get('/api/admin/xui')
    assert.equal(status, 200, JSON.stringify(json))
    assert.equal(json.configured, true)
    assert.equal(json.home, 'Home-reality')
    assert.deepEqual(json.clients.map((client) => client.email), ['me', 'friend', 'off'])

    const [me, friend, off] = json.clients
    assert.equal(me.comment, 'my devices')
    assert.deepEqual([me.up, me.down, me.lastOnline], [10, 20, 1797868384016])
    assert.deepEqual(me.inbounds.map((inbound) => [inbound.remark, inbound.node, inbound.port]), [['Seoul-vless', '', 443], ['Home-reality', 'home', 39444]])
    assert.deepEqual(me.links.map((link) => link.kind), ['sub', 'clash', 'json', 'v2rayn', 'mihomo', 'shadowrocket'])
    assert.equal(me.links[0].url, `${fakeUrl}/sub/${homeSubId}`)
    // Named for their format: Shadowrocket takes a config's from its name, without .yaml it reads its
    // own .conf and fails
    assert.deepEqual(me.links.slice(3).map((link) => link.url), ['v2rayn.json', 'mihomo.yaml', 'shadowrocket.yaml'].map((file) => `http://localhost:5173/sub/${homeSubId}/${file}`))

    // Not on the home inbound: the panel's links only
    assert.deepEqual(friend.links.map((link) => link.kind), ['sub', 'clash', 'json'])
    assert.deepEqual([friend.total, friend.expiryTime], [107374182400, 1800000000000])
    // Disabled: /sub/ doesn't answer it, so no home links
    assert.equal(off.enable, false)
    assert.deepEqual(off.links.map((link) => link.kind), ['sub', 'clash', 'json'])

    // Only GETs, all with the token
    assert.ok(requests.length > 0)
    assert.ok(requests.every((request) => request.method === 'GET'))
    assert.ok(requests.filter((request) => request.path.startsWith('/panel/')).every((request) => request.authorization === `Bearer ${token}`))
  })

  test('is the admin\'s only', async () => {
    assert.equal((await new Client().get('/api/admin/xui')).status, 401)

    const reader = new Client()
    const email = 'reader@example.com'
    assert.equal((await reader.post('/api/auth/register', { username: 'reader', displayName: 'Reader', email, password: 'password reader' })).status, 201)
    assert.equal((await reader.post('/api/auth/verify-email', { token: lastMailTo(server.outbox, email).token })).status, 200)
    assert.equal((await reader.post('/api/auth/login', { login: 'reader', password: 'password reader' })).status, 200)
    assert.equal((await reader.get('/api/admin/xui')).status, 403)
    assert.equal((await reader.get(`/api/admin/xui/qr?text=${encodeURIComponent('https://example.com')}`)).status, 403)
  })

  test('draws a link as a QR code', async () => {
    const { status, json } = await admin.get(`/api/admin/xui/qr?text=${encodeURIComponent(`${fakeUrl}/sub/${homeSubId}`)}`)
    assert.equal(status, 200)
    assert.match(json.svg, /^<svg xmlns="http:\/\/www.w3.org\/2000\/svg" viewBox="0 0 \d+ \d+"/)
    assert.match(json.svg, /<path fill="#000" d="M\d+ \d+h1v1h-1z/)

    assert.equal((await admin.get('/api/admin/xui/qr')).status, 400)
    assert.equal((await admin.get(`/api/admin/xui/qr?text=${'x'.repeat(1025)}`)).status, 400)
  })
})

describe('the home profiles', () => {
  test('v2rayN: a full Xray config around the panel\'s outbound', async () => {
    const { status, type, text, headers } = await profile(homeSubId, 'v2rayn.json')
    assert.equal(status, 200, text)
    assert.equal(type, 'application/json; charset=utf-8')
    assert.equal(headers.get('content-disposition'), "attachment; filename*=UTF-8''home-sunshine.json")
    // The links given out before still answer
    assert.equal((await profile(homeSubId, 'v2rayn')).text, text)
    assert.equal(headers.get('cache-control'), 'no-store')
    const [config] = JSON.parse(text)
    assert.equal(config.remarks, 'Home-sunshine')
    assert.deepEqual(config.outbounds[0], homeOutbound)
    assert.deepEqual(config.outbounds.slice(1).map((outbound) => outbound.tag), ['direct', 'block'])

    // Moonlight's ports and the router's page on 127.0.0.1, the proxy too
    assert.ok(config.inbounds.every((inbound) => inbound.listen === '127.0.0.1'))
    assert.deepEqual(config.inbounds.map((inbound) => inbound.port), [10808, 47984, 47989, 48010, 47998, 47999, 48000, 10080])
    const forward = (port) => config.inbounds.find((inbound) => inbound.port === port).settings
    assert.deepEqual(forward(48010), { address: '10.0.0.242', port: 48010, network: 'tcp' })
    assert.deepEqual(forward(47998), { address: '10.0.0.242', port: 47998, network: 'udp' })
    assert.deepEqual(forward(10080), { address: '10.0.0.1', port: 80, network: 'tcp' })

    // The home LAN and the forwards through the proxy, the rest direct
    const rules = config.routing.rules
    assert.equal(rules[0].inboundTag.length, 7)
    assert.deepEqual(rules.map((rule) => rule.outboundTag), ['proxy', 'proxy', 'direct'])
    assert.deepEqual(rules[1].ip, ['10.0.0.0/24'])

    // RTSP's timeouts on the panel's level (8) and the inbounds' (0)
    for (const level of ['0', '8'])
      assert.deepEqual(config.policy.levels[level], { handshake: 4, connIdle: 300, uplinkOnly: 0, downlinkOnly: 30 })
  })

  test('mihomo: every node of the panel, the home one for the LAN, forwards as listeners', async () => {
    const { status, type, text, headers } = await profile(homeSubId, 'mihomo.yaml')
    assert.equal(status, 200, text)
    assert.equal(type, 'text/yaml; charset=utf-8')
    assert.equal(headers.get('content-disposition'), "attachment; filename*=UTF-8''home-sunshine.yaml")
    assert.equal((await profile(homeSubId, 'mihomo')).text, text)
    assert.match(text, /proxies:\n {2}- name: Seoul-vless\n[\s\S]*\n {2}- name: Home-reality\n/)
    assert.match(text, /public-key: pbk/)
    assert.match(text, /name: PROXY\n {4}type: select\n {4}proxies: \[Seoul-vless, Home-reality, DIRECT\]/)
    assert.match(text, /name: HOME\n {4}type: select\n {4}proxies: \[Home-reality\]/)
    assert.match(text, /geosite: https:\/\/testingcf\.jsdelivr\.net\/gh\/MetaCubeX\/meta-rules-dat@release\/geosite\.dat/)
    assert.match(text, /\{name: sunshine-48010, type: tunnel, listen: 127\.0\.0\.1, port: 48010, network: \[tcp\], target: "?10\.0\.0\.242:48010"?, proxy: HOME\}/)
    assert.match(text, /\{name: sunshine-47998, type: tunnel, listen: 127\.0\.0\.1, port: 47998, network: \[udp\]/)
    assert.match(text, /\{name: router-web, type: tunnel, listen: 127\.0\.0\.1, port: 10080, network: \[tcp\], target: "?10\.0\.0\.1:80"?/)
    // The home LAN first, before the private ranges that hold it
    assert.match(text, /rules:\n {2}- IP-CIDR,10\.0\.0\.0\/24,HOME,no-resolve\n {2}- IP-CIDR,10\.0\.0\.0\/8,DIRECT,no-resolve\n/)
    assert.match(text, / {2}- GEOSITE,cn,DIRECT\n {2}- GEOIP,CN,DIRECT\n {2}- MATCH,PROXY\n/)
  })

  test('Shadowrocket: a Clash config with every node, without what its REALITY can\'t take', async () => {
    const { status, type, text, headers } = await profile(homeSubId, 'shadowrocket.yaml')
    assert.equal(status, 200, text)
    assert.equal(type, 'text/yaml; charset=utf-8')
    // Named .yaml, or Shadowrocket reads it as its own .conf
    assert.equal(headers.get('content-disposition'), "attachment; filename*=UTF-8''home-sunshine.yaml")
    // The links given out before still answer
    assert.equal((await profile(homeSubId, 'shadowrocket')).text, text)
    assert.match(text, /proxies:\n {2}- name: Seoul-vless\n[\s\S]*\n {2}- name: Home-reality\n/)
    assert.match(text, /public-key: pbk/)
    // Shadowrocket's REALITY handshake fails with it
    assert.doesNotMatch(text, /support-x25519mlkem768/)
    // HOME only: PROXY is Shadowrocket's own, the node selected on its home page
    assert.match(text, /proxy-groups:\n {2}- name: HOME\n {4}type: select\n {4}proxies: \[Home-reality\]\n/)
    assert.doesNotMatch(text, /name: PROXY|listeners|GEOSITE|policy-path/)
    // The subscriptions' servers direct first, the home LAN before the private ranges that hold it
    assert.match(text, /rules:\n {2}- DOMAIN,localhost,DIRECT\n {2}- DOMAIN,127\.0\.0\.1,DIRECT\n {2}- IP-CIDR,10\.0\.0\.0\/24,HOME,no-resolve\n {2}- IP-CIDR,10\.0\.0\.0\/8,DIRECT,no-resolve\n/)
    assert.match(text, / {2}- DOMAIN-SUFFIX,cn,DIRECT\n {2}- GEOIP,CN,DIRECT\n {2}- MATCH,PROXY\n/)
  })

  test('only for the enabled clients of the home inbound', async () => {
    for (const [subId, name] of [[otherSubId, 'v2rayn'], [offSubId, 'v2rayn'], ['unknown', 'mihomo'], [homeSubId, 'clash'], [homeSubId, 'sub'], [homeSubId, 'mihomo.json'], [homeSubId, 'v2rayn.yaml'], [homeSubId, 'shadowrocket.json']])
      assert.equal((await profile(subId, name)).status, 404, `${subId}/${name}`)
  })

  test('kept while the panel can\'t be reached', async () => {
    await stopFake()
    // Past the cache's second: the panel is asked again, and fails
    await new Promise((resolve) => setTimeout(resolve, 1100))
    const { status, text } = await profile(homeSubId, 'v2rayn')
    assert.equal(status, 200)
    assert.equal(JSON.parse(text)[0].remarks, 'Home-sunshine')
    assert.equal((await admin.get('/api/admin/xui')).json.clients.length, 3)
    assert.equal((await profile(otherSubId, 'v2rayn')).status, 404)
  })
})
