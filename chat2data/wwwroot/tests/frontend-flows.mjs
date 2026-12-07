// 浏览器流程回归，使用与网关一致的 HTTP 字段，覆盖当前已开放的业务。
// 参数依次为前端地址、Playwright 模块路径、Chromium 可执行文件路径。
import assert from 'node:assert/strict'
const [base, playwrightPath, executablePath] = process.argv.slice(2)
const { chromium } = await import(playwrightPath || 'playwright')
const browser = await chromium.launch({ ...(executablePath ? { executablePath } : {}) })
const context = await browser.newContext({ viewport: { width: 1440, height: 900 } })
const page = await context.newPage()
page.setDefaultTimeout(10000)
const errors = [], requests = [], connections = new Set()
let uploaded = false, sqlite = false, seq = 0, modified = false, expired = false, previewFailure = false, emptyTables = false
page.on('pageerror', error => errors.push(error.message))
await context.addInitScript(() => localStorage.setItem('chat2data.session', 'test-session'))
await context.route('**/api/**', async route => {
  const req = route.request(), url = new URL(req.url()), path = url.pathname
  const fields = req.headers()['content-type']?.includes('application/json') ? req.postDataJSON() : Object.fromEntries(url.searchParams)
  requests.push({ path, fields })
  assert.ok(fields.requestId)
  if (path !== '/api/user/passwd/login') assert.equal(fields.sessionId, 'test-session')
  if (expired) {
    await route.fulfill({ status: 401, contentType: 'application/json', body: JSON.stringify({ requestId: fields.requestId, errorCode: 108, errorMsg: '登录已失效' }) }); return
  }
  let result = {}, extra = {}, errorCode = 0, errorMsg = ''
  if (path === '/api/user/session/login' || path === '/api/user/logout') {}
  else if (path === '/api/user/passwd/login') {
    assert.equal(fields.nickname, '测试用户'); assert.equal(fields.password, 'Test-123456!')
    result = { sessionId: 'test-session' }
  }
  else if (path === '/api/user/info') result = { userInfo: { userId: 'user', nickname: '测试用户', email: 'test@example.com' } }
  else if (path === '/api/file/upload/info') {
    assert.equal(fields.fileInfo.fileExt, 'xlsx')
    result = { fileId: 'excel-1' }
  } else if (path === '/api/file/upload') {
    assert.equal(req.headers()['content-type'], 'application/octet-stream')
    assert.equal(fields.fileId, 'excel-1')
    assert.equal(req.postDataBuffer().toString(), 'workbook')
    uploaded = true; result = { fileId: 'excel-1' }
  } else if (path === '/api/file/sqlite/upload') {
    assert.equal(fields.filename, '样例.db')
    assert.equal(req.postDataBuffer().toString(), 'sqlite')
    sqlite = true; result = { fileId: 'sqlite-1' }
  } else if (path === '/api/file/info') {
    assert.equal(fields.fileId, 'sqlite-1')
    result = { fileId: 'sqlite-1', fileName: '样例.db', fileSize: 6, fileExt: 'db', uploadTime: Date.now() }
  } else if (path === '/api/file/list') {
    result = { fileList: [
      ...(uploaded ? [{ fileId: 'excel-1', fileName: '样例.xlsx', fileSize: 8, uploadTime: Date.now() }] : []),
      ...(sqlite ? [{ fileId: 'sqlite-1', fileName: '样例.db', fileSize: 6, uploadTime: Date.now() }] : []),
    ] }
  } else if (path === '/api/file/preview') {
    if (previewFailure) {
      previewFailure = false
      await route.fulfill({ status: 503, contentType: 'application/json', body: JSON.stringify({ requestId: fields.requestId, errorCode: 702, errorMsg: '服务暂时忙，请重试' }) }); return
    }
    const sheet = (name, page = 1) => ({ name, totalRows: 51, colCount: 2, currentPage: page, totalPages: 2, pageSize: 50, columns: ['名称', '数值'], data: [[`${name}-${page}`, '10']] })
    result = { fileId: 'excel-1', fileName: '样例.xlsx', fileSize: 8, fileExt: 'xlsx', excelData: { sheets: fields.sheetName ? [sheet(fields.sheetName, fields.page)] : [sheet('明细'), sheet('统计')] } }
  } else if (path === '/api/file/download') {
    await route.fulfill({ contentType: 'application/octet-stream', body: 'workbook' }); return
  } else if (path === '/api/file/sqlite-1' && req.method() === 'DELETE') {
    if (connections.size) { errorCode = 208; errorMsg = '请先断开 SQLite 连接再删除文件' }
    else sqlite = false
  } else if (path === '/api/db/connect') {
    if (fields.database.type === 'MySQL') {
      assert.equal(fields.database.MySQL.port, 3306)
      assert.equal(fields.database.MySQL.password, '')
    } else {
      assert.equal(fields.database.SQLite.fileId, 'sqlite-1')
      assert.equal(fields.database.SQLite.readonly, false)
    }
    const id = `connection-${++seq}`; connections.add(id); result = { connectionId: id }
  } else if (path === '/api/db/tables') result = { tableList: emptyTables ? [] : ['sales', 'products'] }
  else if (path === '/api/db/connection/status') extra = { tempTables: modified ? ['sales'] : [], hasModifications: modified }
  else if (path === '/api/db/table/data') {
    assert.equal(typeof fields.forceOriginal, 'boolean')
    result = { tableSchema: { columnInfo: [{ name: 'title', type: 'TEXT' }] }, tableData: { rows: [{ cells: [`${fields.tableName}-${fields.forceOriginal ? 'original' : 'backup'}`] }] } }
  } else if (path === '/api/db/disconnect') connections.delete(fields.connectionId)
  else throw new Error(`意外请求 ${path}`)
  await route.fulfill({ contentType: 'application/json', body: JSON.stringify({ requestId: fields.requestId, errorCode, errorMsg, result, ...extra }) })
})
const go = async route => { await page.evaluate(route => { location.hash = '/' + route }, route) }
try {
  await page.goto(base)
  await page.getByRole('button', { name: '选择文件', exact: true }).waitFor()
  assert.equal(await page.getByRole('button', { name: '选择文件', exact: true }).isEnabled(), true)
  await page.locator('input[type=file]').first().setInputFiles({ name: '样例.xlsx', mimeType: 'application/vnd.openxmlformats-officedocument.spreadsheetml.sheet', buffer: Buffer.from('workbook') })
  await page.getByText('明细-1', { exact: true }).waitFor()
  previewFailure = true
  await page.getByRole('button', { name: '下一页', exact: true }).click()
  await page.getByText('服务暂时忙，请重试', { exact: true }).waitFor()
  await page.getByRole('button', { name: '重试', exact: true }).click()
  await page.getByText('明细-2', { exact: true }).waitFor()
  await page.getByRole('tab', { name: '统计', exact: true }).click()
  await page.getByText('统计-1', { exact: true }).waitFor()
  await page.getByRole('button', { name: '更换文件', exact: true }).click()
  await page.getByRole('button', { name: '从我的文件中选择', exact: true }).click()
  await page.getByRole('button', { name: /样例.xlsx/ }).click()
  await page.getByText('明细-1', { exact: true }).waitFor()
  await page.reload()
  await page.getByText('明细-1', { exact: true }).waitFor()
  assert.ok(page.url().includes('file=excel-1'))
  await go('files')
  const download = page.waitForEvent('download')
  await page.getByRole('button', { name: '下载 样例.xlsx', exact: true }).click()
  assert.equal((await download).suggestedFilename(), '样例.xlsx')
  assert.equal(await page.getByRole('button', { name: '删除 样例.xlsx', exact: true }).isDisabled(), true)
  await go('db')
  await page.getByLabel('主机地址', { exact: true }).fill('mysql-service')
  await page.getByLabel('数据库名称', { exact: true }).fill('sales')
  await page.getByLabel('用户名', { exact: true }).fill('reader')
  await page.getByRole('button', { name: '连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  await page.getByLabel('切换数据表').selectOption('products')
  await page.getByText('products-backup', { exact: true }).waitFor()
  emptyTables = true
  await page.getByRole('button', { name: '刷新数据', exact: true }).click()
  await page.getByText('数据库中没有数据表', { exact: true }).waitFor()
  emptyTables = false
  await page.getByRole('button', { name: '刷新数据', exact: true }).click()
  await page.getByText('products-backup', { exact: true }).waitFor()
  await page.getByRole('button', { name: '断开连接', exact: true }).click()
  await page.getByRole('tab', { name: 'SQLite', exact: true }).click()
  await page.locator('input[type=file]').setInputFiles({ name: '样例.db', mimeType: 'application/octet-stream', buffer: Buffer.from('sqlite') })
  await page.getByRole('button', { name: '上传', exact: true }).click()
  await page.getByRole('button', { name: '已上传', exact: true }).waitFor()
  modified = true
  await page.getByRole('button', { name: '连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  await page.getByRole('button', { name: '原表', exact: true }).click()
  await page.getByText('sales-original', { exact: true }).waitFor()
  await go('files')
  await page.getByRole('button', { name: '预览 样例.db', exact: true }).click()
  await page.getByText('当前已有数据库连接，断开后可连接「样例.db」。', { exact: true }).waitFor()
  assert.equal(connections.size, 1)
  assert.equal(seq, 2)
  await page.getByRole('button', { name: '断开连接', exact: true }).click()
  await page.getByRole('button', { name: '连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  await go('files')
  await page.getByRole('button', { name: '删除 样例.db', exact: true }).click()
  await page.getByRole('button', { name: '确认删除', exact: true }).click()
  await page.getByText('请先断开 SQLite 连接再删除文件', { exact: true }).waitFor()
  await page.getByRole('button', { name: '取消', exact: true }).click()
  await go('db')
  await page.getByRole('button', { name: '断开连接', exact: true }).click()
  await go('files')
  await page.getByRole('button', { name: '删除 样例.db', exact: true }).click()
  await page.getByRole('button', { name: '确认删除', exact: true }).click()
  await page.getByText('文件已删除。', { exact: true }).waitFor()
  await go('history')
  await page.getByText('AI 会话待开放', { exact: true }).waitFor()
  await page.setViewportSize({ width: 390, height: 844 })
  await go('excel')
  await page.getByRole('button', { name: '选择文件', exact: true }).waitFor({ state: 'visible' })
  assert.equal(requests.filter(item => item.path.startsWith('/api/ai/') || item.path === '/api/file/chat/map').length, 0)
  await go('profile')
  await page.getByRole('button', { name: '深色', exact: true }).click()
  assert.equal(await page.locator('html').evaluate(el => el.classList.contains('dark')), true)
  await page.getByRole('button', { name: '退出登录', exact: true }).click()
  await page.getByRole('heading', { name: '登录 Chat2Data' }).waitFor()
  assert.equal(await page.evaluate(() => localStorage.getItem('chat2data.session')), null)
  await page.getByLabel('昵称或邮箱', { exact: true }).fill('测试用户')
  await page.getByLabel('密码', { exact: true }).fill('Test-123456!')
  await page.getByRole('button', { name: '登录', exact: true }).click()
  await page.getByRole('heading', { name: '个人中心', exact: true }).waitFor()
  expired = true
  await page.reload()
  await page.getByRole('heading', { name: '登录 Chat2Data' }).waitFor()
  assert.equal(await page.evaluate(() => localStorage.getItem('chat2data.session')), null)
  assert.deepEqual(errors, [])
  assert.equal(connections.size, 0)
  console.log('PASS Excel 上传/分页/换表/已有文件/下载、MySQL 空密码连接/换表/断连、SQLite 上传/原表切换/占用提示/断连删除、预览失败重试、刷新恢复预览、文件详情、空数据库刷新、AI 隔离、移动端入口、主题、退出登录、密码登录、会话失效')
} finally { await browser.close() }
