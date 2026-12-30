// Accounts' resumes (pnpm test:api): writing, publishing, who sees what, the photo, the link, the
// admin's list and what deleting an account leaves.

import assert from 'node:assert/strict'
import { after, before, describe, test } from 'node:test'
import { adminPassword, baseUrl, Client, mailTo, startServer, totp } from './server.mjs'

let server
let admin
let ann

before(async () => {
  server = await startServer()
  admin = new Client()
  assert.equal((await admin.post('/api/auth/login', { login: 'author', password: adminPassword, totp: totp(server.adminTotpSecret) })).status, 200)
  ann = await makeUser('ann')
})

after(async () => {
  if (process.exitCode && server)
    console.log(server.log.join(''))
  await server?.stop()
})

// The smallest PNG: one transparent pixel
const png = Buffer.from(
  '89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154789c6360000002000154a24f5d0000000049454e44ae426082',
  'hex',
)

async function makeUser(name, verified = true) {
  const client = new Client()
  const email = `${name}@example.com`
  assert.equal((await client.post('/api/auth/register', { username: name, displayName: `${name} Name`, email, password: `password ${name}` })).status, 201)
  if (verified)
    assert.equal((await client.post('/api/auth/verify-email', { token: (await mailTo(server.outbox, email)).token })).status, 200)
  assert.equal((await client.post('/api/auth/login', { login: name, password: `password ${name}` })).status, 200)
  client.id = (await client.get('/api/auth/me')).json.user.id
  return client
}

const zh = { name: '安', headline: '服务端开发', body: '## 工作\n\n### 某公司 - 工程师 | 2024 - 至今\n\n做事', version: 0 }

async function write(client, text = zh, lang = 'zh') {
  const saved = await client.put(`/api/resume/texts/${lang}`, text)
  assert.equal(saved.status, 200, JSON.stringify(saved.json))
  const published = await client.post(`/api/resume/texts/${lang}/publish`, { version: saved.json.version })
  assert.equal(published.status, 200, JSON.stringify(published.json))
  return published.json
}

const photo = (client, path) => client.binary('GET', path)

describe('resumes', () => {
  const nobody = new Client()

  test('nothing yet: the defaults, private', async () => {
    const mine = await ann.get('/api/resume')
    assert.equal(mine.status, 200)
    assert.deepEqual(mine.json, {
      settings: { template: 'classic', font: 'blog', public: false, link: null, phone: '', email: '', showPhone: 'never', showEmail: 'never', showPhoto: 'never' },
      texts: [],
      photo: null,
    })
    assert.equal((await nobody.get('/api/resume')).status, 401)
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 404)
  })

  test('saving, and two pages saving over each other', async () => {
    assert.equal((await ann.put('/api/resume/texts/fr', zh)).status, 404)
    const invalid = await ann.put('/api/resume/texts/zh', { ...zh, name: '', body: 'x'.repeat(20001) })
    assert.deepEqual([invalid.status, invalid.json.error.fields], [400, { name: 'required', body: 'too_long' }])

    const saved = await ann.put('/api/resume/texts/zh', zh)
    assert.equal(saved.status, 200)
    assert.deepEqual([saved.json.version, saved.json.publishedAt, saved.json.changed, saved.json.body], [1, null, true, zh.body])
    // Another first one, or one from an older version
    assert.equal((await ann.put('/api/resume/texts/zh', zh)).json.error.code, 'resume_changed')
    assert.equal((await ann.put('/api/resume/texts/zh', { ...zh, version: 1, headline: '后端' })).json.version, 2)
    const stale = await ann.put('/api/resume/texts/zh', { ...zh, version: 1 })
    assert.deepEqual([stale.status, stale.json.error.code], [409, 'resume_changed'])
    assert.equal((await ann.post('/api/resume/texts/zh/publish', { version: 1 })).status, 409)
    assert.equal((await ann.get('/api/resume')).json.texts[0].headline, '后端')
  })

  test('others see what is published, once it is public', async () => {
    await ann.patch('/api/resume', { public: true })
    // Public, never published
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 404)
    assert.equal((await nobody.get('/api/people/ann')).json.resume, false)

    const published = await ann.post('/api/resume/texts/zh/publish', { version: 2 })
    assert.deepEqual([published.status, published.json.changed], [200, false])
    assert.ok(published.json.publishedAt)
    const seen = await nobody.get('/api/people/ann/resume?lang=zh')
    assert.equal(seen.status, 200)
    assert.deepEqual([seen.json.name, seen.json.headline, seen.json.langs, seen.json.phone, seen.json.email, seen.json.photo],
      ['安', '后端', ['zh'], null, null, null])
    assert.equal((await nobody.get('/api/people/ann')).json.resume, true)

    // Not the working copy
    const edited = await ann.put('/api/resume/texts/zh', { ...zh, name: '还没发布', version: 2 })
    assert.equal(edited.json.changed, true)
    assert.equal((await nobody.get('/api/people/ann/resume?lang=zh')).json.name, '安')

    const other = await nobody.get('/api/people/ann/resume?lang=en')
    assert.deepEqual([other.status, other.json.error.code, other.json.error.translations], [404, 'not_in_lang', ['zh']])
    await write(ann, { ...zh, name: 'Ann' }, 'en')
    assert.deepEqual((await nobody.get('/api/people/ann/resume?lang=en')).json.langs, ['zh', 'en'])

    // Private again: nobody, the admin included
    await ann.patch('/api/resume', { public: false })
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 404)
    assert.equal((await admin.get('/api/people/ann/resume')).status, 404)
    assert.equal((await nobody.get('/api/people/ann')).json.resume, false)
  })

  test('the link, and what each viewer is shown of the contacts', async () => {
    const set = await ann.patch('/api/resume', {
      public: true, link: true, phone: '123 456', email: 'ann@work.example', showPhone: 'link', showEmail: 'public',
    })
    assert.equal(set.status, 200)
    const token = set.json.settings.link
    assert.match(token, /^[A-Za-z0-9_-]{32}$/)
    // Kept by a change of something else, and by asking for one again
    assert.equal((await ann.patch('/api/resume', { template: 'blog', font: 'kai', link: true })).json.settings.link, token)

    const open = (await nobody.get('/api/people/ann/resume')).json
    assert.deepEqual([open.template, open.font, open.phone, open.email], ['blog', 'kai', null, 'ann@work.example'])
    const linked = (await nobody.get(`/api/resume-links/${token}`)).json
    assert.deepEqual([linked.phone, linked.email], ['123 456', 'ann@work.example'])

    // The link alone opens a private one
    await ann.patch('/api/resume', { public: false, showEmail: 'never' })
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 404)
    assert.equal((await nobody.get(`/api/resume-links/${token}`)).json.email, null)

    const renewed = (await ann.post('/api/resume/link')).json.settings.link
    assert.notEqual(renewed, token)
    assert.equal((await nobody.get(`/api/resume-links/${token}`)).status, 404)
    assert.equal((await nobody.get(`/api/resume-links/${renewed}`)).status, 200)
    assert.equal((await ann.patch('/api/resume', { link: false })).json.settings.link, null)
    assert.equal((await nobody.get(`/api/resume-links/${renewed}`)).status, 404)
    assert.equal((await nobody.get('/api/resume-links/short')).status, 404)

    const invalid = await ann.patch('/api/resume', { template: 'neon', font: 'comic', showPhone: 'friends', email: 'nowhere' })
    assert.deepEqual(invalid.json.error.fields, { template: 'invalid', font: 'invalid', email: 'invalid', showPhone: 'invalid' })
    // "" clears one
    assert.equal((await ann.patch('/api/resume', { phone: '' })).json.settings.phone, '')
  })

  test('settings changed at the same time are all kept', async () => {
    const before = (await ann.get('/api/resume')).json.settings
    for (let round = 0; round < 20; round++) {
      const sent = { phone: `1${round}`, email: `a${round}@work.example`, public: round % 2 === 0, template: round % 2 ? 'modern' : 'blog' }
      const answers = await Promise.all(Object.entries(sent).map(([key, value]) => ann.patch('/api/resume', { [key]: value })))
      assert.ok(answers.every((answer) => answer.status === 200))
      const { phone, email, public: open, template } = (await ann.get('/api/resume')).json.settings
      assert.deepEqual({ phone, email, public: open, template }, sent)
    }
    const { link: _link, ...rest } = before
    await ann.patch('/api/resume', rest)
  })

  test('the photo: checked at every read, never cached', async () => {
    assert.equal((await ann.upload('/api/resume/photo', Buffer.from('not a picture'))).json.error.fields.file, 'unsupported_type')
    assert.equal((await ann.upload('/api/resume/photo', Buffer.concat([png, Buffer.alloc(300 * 1024)]))).json.error.fields.file, 'too_long')
    const set = await ann.upload('/api/resume/photo', png)
    assert.equal(set.status, 200)

    const own = await photo(ann, set.json.photo)
    assert.deepEqual([own.status, own.headers.get('content-type'), own.headers.get('cache-control')], [200, 'image/png', 'private, no-store'])
    assert.ok(own.data.equals(png))
    assert.equal((await photo(nobody, '/api/resume/photo')).status, 401)

    const token = (await ann.patch('/api/resume', { public: true, link: true })).json.settings.link
    const paths = ['/api/people/ann/resume/photo', `/api/resume-links/${token}/photo`]
    const statuses = async () => [(await photo(nobody, paths[0])).status, (await photo(nobody, paths[1])).status]
    assert.deepEqual(await statuses(), [404, 404])
    await ann.patch('/api/resume', { showPhoto: 'link' })
    assert.deepEqual(await statuses(), [404, 200])
    assert.equal((await nobody.get('/api/people/ann/resume')).json.photo, null)
    await ann.patch('/api/resume', { showPhoto: 'public' })
    assert.deepEqual(await statuses(), [200, 200])
    const url = (await nobody.get('/api/people/ann/resume')).json.photo
    assert.equal((await photo(nobody, url)).status, 200)
    await ann.patch('/api/resume', { public: false })
    assert.deepEqual(await statuses(), [404, 200])

    assert.equal((await ann.delete('/api/resume/photo')).json.photo, null)
    assert.deepEqual(await statuses(), [404, 404])
  })

  test('versions: what was published, its owner’s alone', async () => {
    const list = (await ann.get('/api/resume/texts/zh/revisions')).json.revisions
    assert.deepEqual(list.map((revision) => [revision.name, revision.body]), [['安', '']])
    const version = (await ann.get('/api/resume')).json.texts.find((text) => text.lang === 'zh').version
    await ann.post('/api/resume/texts/zh/publish', { version })
    assert.deepEqual((await ann.get('/api/resume/texts/zh/revisions')).json.revisions.map((revision) => revision.name), ['还没发布', '安'])
    const one = await ann.get(`/api/resume/revisions/${list[0].id}`)
    assert.equal(one.json.body, zh.body)
    const ben = await makeUser('ben')
    assert.equal((await ben.get(`/api/resume/revisions/${list[0].id}`)).status, 404)
  })

  test('taken down by the admin, and given back', async () => {
    await ann.patch('/api/resume', { public: true })
    const token = (await ann.get('/api/resume')).json.settings.link
    assert.equal((await ann.get('/api/admin/resumes')).status, 403)
    const list = (await admin.get('/api/admin/resumes')).json
    assert.deepEqual(list.resumes.map((resume) => [resume.username, resume.name, resume.langs, resume.denied]), [['ann', '还没发布', ['zh', 'en'], false]])
    assert.match(server.console('resume list'), /ann +还没发布 +zh, ?en/)
    assert.match(server.console('resume show ann'), /还没发布[^]*phone: not shown/)

    assert.match(server.console('account deny ann resume'), /may not: resume/)
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 404)
    assert.equal((await nobody.get(`/api/resume-links/${token}`)).status, 404)
    assert.equal((await nobody.get('/api/people/ann')).json.resume, false)
    assert.equal((await ann.patch('/api/resume', { public: true })).json.error.code, 'not_allowed')
    // Its owner still reads it
    assert.equal((await ann.get('/api/resume')).json.texts.length, 2)
    assert.equal((await admin.get('/api/admin/resumes')).json.resumes[0].denied, true)
    server.console('account allow ann resume')
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 200)

    // Banned: not shown either
    await admin.post(`/api/admin/users/${ann.id}/ban`, { reason: 'x', days: 1 })
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 404)
    await admin.delete(`/api/admin/users/${ann.id}/ban`)
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 200)
  })

  test('an address not confirmed writes none', async () => {
    const eve = await makeUser('eve', false)
    assert.equal((await eve.put('/api/resume/texts/zh', zh)).json.error.code, 'email_unverified')
    assert.equal((await eve.patch('/api/resume', { public: true })).status, 403)
  })

  test('deleting: a language, all of it, the account keeping its comments', async () => {
    assert.equal((await ann.delete('/api/resume/texts/en')).status, 200)
    assert.deepEqual((await nobody.get('/api/people/ann/resume')).json.langs, ['zh'])
    assert.equal((await ann.delete('/api/resume')).status, 200)
    assert.deepEqual((await ann.get('/api/resume')).json.texts, [])
    assert.equal((await nobody.get('/api/people/ann/resume')).status, 404)

    // Anonymized, the row of the account stays: nothing of the resume may
    await write(ann)
    await ann.upload('/api/resume/photo', png)
    const token = (await ann.patch('/api/resume', { public: true, link: true, showPhoto: 'public' })).json.settings.link
    assert.equal((await nobody.get(`/api/resume-links/${token}`)).status, 200)
    assert.equal(server.count('resume_photo') ?? 1, 1)
    assert.equal((await admin.request('DELETE', `/api/admin/users/${ann.id}?mode=anonymize`)).status, 200)
    for (const path of ['/api/people/ann/resume', `/api/people/deleted_${ann.id}/resume`, `/api/resume-links/${token}`])
      assert.equal((await nobody.get(path)).status, 404, path)
    for (const table of ['resume', 'resume_text', 'resume_revision', 'resume_photo'])
      assert.equal(server.count(table) ?? 0, 0, table)
  })
})
