// 使用独立测试账号和真实网关。只清理本次创建的会话、连接和文件。
import assert from 'node:assert/strict'
import { randomUUID } from 'node:crypto'
import { mkdtempSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { DatabaseSync } from 'node:sqlite'
import { fileURLToPath } from 'node:url'

const [base, playwrightPath, executablePath] = process.argv.slice(2)
const sessionId = process.env.CHAT2DATA_TEST_SESSION
assert.ok(base && sessionId, '请提供网关地址和独立测试账号的 CHAT2DATA_TEST_SESSION')
const { chromium } = await import(playwrightPath || 'playwright')
const browser = await chromium.launch(executablePath ? { executablePath } : {})
const page = await browser.newPage({ viewport: { width: 1440, height: 900 } })
await page.addInitScript(id => localStorage.setItem('chat2data.session', id), sessionId)
const errors = []
page.on('pageerror', error => errors.push(error.message))
const dir = mkdtempSync(join(tmpdir(), 'chat2data-ai-'))
const main = page.getByRole('main')
const button = name => main.getByRole('button', { name, exact: true })
const log = main.getByRole('log')
const sessions = new Set(), files = new Set()
let connectionId

async function api(path, body = {}, method = 'POST') {
  const data = { requestId: randomUUID(), sessionId, ...body }
  const response = await page.request.fetch(new URL('/api/' + path, base).href,
    { method, ...(method === 'POST' ? { data } : { params: data }) })
  const reply = await response.json()
  assert.equal(reply.errorCode, 0, path + ' ' + reply.errorMsg)
  return reply.result
}

// 从页面发起操作，同时核对服务端返回的 ID 和实际流结束标记。
async function action(path, perform) {
  const response = page.waitForResponse(r => new URL(r.url()).pathname === '/api/' + path)
  await perform()
  return await response
}
async function create() {
  const response = await action('ai/session/create', () => button('新建会话').click())
  const id = (await response.json()).result.chatSessionId
  sessions.add(id)
  await page.waitForURL(url => url.hash.includes('open=' + id))
  await main.locator('[role="textbox"][contenteditable="true"]').waitFor()
  return id
}
async function ask(message) {
  await main.getByLabel('输入消息').fill(message)
  const response = await action('ai/sendStreamMessage', () => button('发送消息').click())
  const body = await response.text()
  assert.equal(body.match(/data: \[DONE\]/g)?.length, 1, body.slice(-180))
  await button('发送消息').waitFor()
  assert.equal(await log.getByRole('alert').count(), 0)
  return await log.innerText()
}
async function upload(path, file) {
  const response = await action(path, () => main.locator('input[type=file]').first().setInputFiles(file))
  const id = new URL(response.url()).searchParams.get("fileId")
  assert.ok(id)
  files.add(id)
  return id
}
try {
  page.setDefaultTimeout(30000)
  await page.goto(base + '/#/plain')
  const plain = await create()
  assert.match(await ask('只回答数字，12 加 7 等于多少？'), /19/)
  assert.match(await ask('把上一个答案加一，只回答数字。'), /20/)
  await page.reload()
  await log.getByText('20', { exact: true }).first().waitFor()
  assert.equal((await api('ai/history', { chatSessionId: plain })).messageList.length, 4)
  console.log('PASS 普通对话、追问和刷新恢复')

  // 先传文件再建会话，核对多工作表定位，单条删除后仍可访问原件。
  await page.goto(base + '/#/excel')
  const workbook = fileURLToPath(new URL('../../tests/svc_excelParserService/fixtures/multipleWorksheets.xlsx', import.meta.url))
  const excelId = await upload('file/upload', workbook)
  await main.getByRole('tab', { name: '员工名单' }).waitFor()
  const excel = await create()
  assert.match(await ask('查询员工名单工作表中研发部门的员工姓名。'), /王五/)
  assert.equal((await api('ai/history', { chatSessionId: excel })).fileId, excelId)
  await api('ai/delete', { chatSessionId: excel })
  sessions.delete(excel)
  assert.equal((await api('file/preview', { fileId: excelId })).excelData.sheets.length, 3)
  // 已删除的会话应在握手时直接返回业务错误，浏览器收到普通 JSON。
  const rejected = await page.request.post(new URL('/api/ai/sendStreamMessage', base).href, {
    data: { requestId: randomUUID(), sessionId, chatSessionId: excel, message: '继续查询' },
  })
  assert.equal((await rejected.json()).errorCode, 601)
  console.log('PASS Excel 关联、工作表定位、单条会话清理和握手错误')

  // 用临时 SQLite 文件验证分析、图表、写入确认和原表切换。
  const path = join(dir, 'orders.db')
  const db = new DatabaseSync(path)
  db.exec("CREATE TABLE orders(category TEXT, qty INTEGER); INSERT INTO orders VALUES ('配件',5),('配件',7),('文具',3)")
  db.close()
  await page.goto(base + '/#/db')
  await main.getByRole('tab', { name: 'SQLite', exact: true }).click()
  await button('上传新文件').click()
  await main.locator('input[type=file]').setInputFiles(path)
  await button('上传').click()
  await button('已上传').waitFor()
  const connected = await action('db/connect', () => button('连接').click())
  // 使用浏览器最终提交的文件 ID 校验关联，上传采用 XMLHttpRequest。
  files.add(connected.request().postDataJSON().database.SQLite.fileId)
  connectionId = (await connected.json()).result.connectionId
  await main.getByText('文具', { exact: true }).waitFor()
  const dbChat = new URLSearchParams(new URL(page.url()).hash.split('?')[1]).get('open')
  assert.ok(dbChat)
  sessions.add(dbChat)
  await ask('按 category 分组计算 qty 总和，别名 total，生成柱状图并回答具体数值。')
  await main.getByRole('tab', { name: '结果分析' }).click()
  await main.locator('figure .recharts-bar').waitFor()
  const history = await api('ai/history', { chatSessionId: dbChat })
  const chart = history.messageList.at(-1).analysisResult.charts[0]
  assert.equal(chart.data.find(p => p.name === '配件').value, 12)
  await page.reload()
  await main.getByRole('tab', { name: '结果分析' }).click()
  await main.locator('figure .recharts-bar').waitFor()
  // 只在测试环境明确配置本地 SMTP 收件器时验证邮件工具。
  if (process.env.CHAT2DATA_TEST_LOCAL_SMTP === '1') {
    await ask('请将刚才的分析结果发送到我的注册邮箱。')
    await log.getByText('发送分析邮件', { exact: true }).waitFor()
    const saved = await api('ai/history', { chatSessionId: dbChat })
    assert.equal(saved.messageList.at(-1).toolActivities[0].status, 'succeeded')
    await page.reload()
    await log.getByText('发送分析邮件', { exact: true }).waitFor()
    console.log('PASS 邮件工具调用与历史恢复')
  }
  await main.getByRole('tab', { name: '表预览' }).click()
  const plan = await ask('把 category 等于文具的记录的 qty 更新为整数 18。')
  await ask(plan.match(/确认执行 [^」]+/)[0])
  await main.getByRole('cell', { name: '18', exact: true }).waitFor()
  await button('原表').click()
  await main.getByRole('cell', { name: '3', exact: true }).waitFor()
  assert.deepEqual(errors, [])
  console.log('PASS SQLite 查询、图表恢复、确认写入和原表核对')
} finally {
  try {
    if (connectionId) await api('db/disconnect', { connectionId })
    for (const chatSessionId of sessions) await api('ai/delete', { chatSessionId })
    for (const id of files) await api('file/' + id, {}, 'DELETE')
  } finally {
    rmSync(dir, { recursive: true })
    await browser.close()
  }
}
