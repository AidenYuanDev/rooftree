import { readFileSync, writeFileSync } from 'node:fs'
import { expect, type Cookie, type Page } from '@playwright/test'
import { adminPassword, lastMailTo, totp } from '../../tests/server.mjs'
import { loginFile, stateFile } from './global-setup'

interface State {
  adminTotpSecret: string
  outbox: string
}

export const state = (): State => JSON.parse(readFileSync(stateFile, 'utf8')) as State

export function mailTo(address: string) {
  return lastMailTo(state().outbox, address) as { text: string; token: string } | undefined
}

// The admin's last TOTP step and cookies, in a file: a worker is a process of its own, and Playwright
// starts another after a failure, for a retry and for each --repeat-each, whose variables start over.
// One worker at a time (workers: 1), no locking
interface Login {
  lastStep: number
  cookies?: Cookie[]
}

function readLogin(): Login {
  try {
    return JSON.parse(readFileSync(loginFile, 'utf8')) as Login
  } catch {
    return { lastStep: 0 }
  }
}

function writeLogin(login: Login) {
  writeFileSync(loginFile, JSON.stringify(login))
}

// TOTP codes can't be reused and the server takes one step around now at most: each login uses a
// later step than the one before, waiting for time to move on when it has to
async function nextTotp(): Promise<string> {
  for (;;) {
    const now = Math.floor(Date.now() / 30000)
    const login = readLogin()
    const step = Math.max(now, login.lastStep + 1)
    if (step <= now + 1) {
      writeLogin({ ...login, lastStep: step })
      return totp(state().adminTotpSecret, step - now)
    }
    await new Promise((resolve) => setTimeout(resolve, (now + 1) * 30000 - Date.now() + 100))
  }
}

// The page's layout is settled: React has it (root.tsx's HydratedMark) and its web fonts are in. Before,
// a link can move between Playwright finding it still and the click: the fallback font's text is wider
// than Geist's, and the dev server swaps the prerendered CSS for its own, registering the fonts again
export async function settled(page: Page) {
  await page.locator('html[data-hydrated]').waitFor({ state: 'attached' })
  await page.evaluate(async () => {
    await document.fonts.ready
    await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)))
  })
}

// The admin's cookies after its first login, for the next tests. A login of its own each would need a
// later TOTP step every time: after two logins in one 30-second window, the third waits for the next
// window, up to 30 seconds, the whole of a test's timeout (a test failing now and then, depending on
// where in the window the run got to it)
export async function loginAsAdmin(page: Page, lang: 'zh' | 'en' = 'en') {
  const adminCookies = readLogin().cookies
  if (adminCookies) {
    await page.context().addCookies(adminCookies)
    await page.goto(`/${lang}`)
    await expect(page.getByRole('button', { name: 'The Author' })).toBeVisible()
    return
  }

  await page.goto(`/${lang}/login`)
  await page.getByLabel(lang === 'en' ? 'User name or email' : '用户名或邮箱').fill('author')
  await page.getByLabel(lang === 'en' ? 'Password' : '密码', { exact: true }).fill(adminPassword)
  await page.getByRole('button', { name: lang === 'en' ? 'Log in' : '登录' }).click()
  await page.getByLabel(lang === 'en' ? 'Verification code' : '两步验证码').fill(await nextTotp())
  await page.getByRole('button', { name: lang === 'en' ? 'Log in' : '登录' }).click()
  await expect(page.getByRole('button', { name: 'The Author' })).toBeVisible()
  writeLogin({ ...readLogin(), cookies: await page.context().cookies() })
}
