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
let excelRegistrations = 0, oldExcelAttempts = 0, logoutFailure = false, disconnectFailure = false
let mysqlPassword = 'sample-password'
let created = 0, cancelSwitch = false, failures = 0
const mappedFiles = new Map()
page.on('dialog', dialog => cancelSwitch ? dialog.dismiss() : dialog.accept())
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
  let result = {}, extra = {}, errorCode = 0, errorMsg = '', status = 200
  if (path === '/api/user/session/login') {}
  else if (path === '/api/ai/session/create') result = { chatSessionId: 'chat-' + ++created, modelConfigId: 'test' }
  else if (path === '/api/ai/history' && fields.chatSessionId === 'legacy') result = {
    dbConnectionInfo: JSON.stringify({ tableName: 'sales' }),
    messageList: [{ id: 'q', role: 'user', content: '历史问题' }, { id: 'a', role: 'assistant', content: '历史回答' }],
  }
  else if (path === '/api/ai/sendStreamMessage') {
    assert.equal(fields.chatSessionId, 'legacy')
    if (fields.message === '批量新增') {
      const content = '待新增「sales」工作副本中的数据。\n\n写入值：id = 6\n\n确认后发送「确认执行 message-1-2-3-4」。'
      return route.fulfill({ contentType: 'text/event-stream', body: 'data: ' + JSON.stringify({ content }) + '\n\ndata: [DONE]\n\n' })
    }
    if (fields.message === '确认执行 message-1-2-3-4') {
      return route.fulfill({ contentType: 'text/event-stream', body: 'data: ' + JSON.stringify({ errorCode: 307, errorMsg: '外键校验失败。请确认关联编号在原数据库的父表中存在。' }) + '\n\n' })
    }
    assert.equal(fields.message, '历史问题')
    assert.equal(fields.tableName, 'sales')
    assert.ok(connections.has(fields.connectionId))
    return route.fulfill({ contentType: 'text/event-stream', body: 'data: {"content":"重发成功"}\n\ndata: [DONE]\n\n' })
  }
  else if (path === '/api/ai/history') result = { messageList: [], fileId: mappedFiles.get(fields.chatSessionId) }
  else if (path === '/api/file/chat/map') mappedFiles.set(fields.chatSessionId, fields.fileId)
  else if (path === '/api/ai/models') result = { modelList: [{ modelConfigId: 'test', modelName: '测试模型', modelDesc: '模型说明' }] }
  else if (path === '/api/ai/chatSessionLists') result = { chatSessionLists: [] }
  else if (path === '/api/user/logout') {
    if (logoutFailure) {
      logoutFailure = false
      status = 503; errorCode = 700; errorMsg = '网关无法调用用户服务'
    } else connections.clear() // 网关退出成功后回收该登录会话的连接。
  }
  else if (path === '/api/user/passwd/login') {
    assert.equal(fields.nickname, '测试用户'); assert.equal(fields.password, 'Test-123456!')
    result = { sessionId: 'test-session' }
  }
  else if (path === '/api/user/info') result = { userInfo: { userId: 'user', nickname: '测试用户', email: 'test@example.com' } }
  else if (path === '/api/file/upload/info') {
    assert.equal(fields.fileInfo.fileExt, 'xlsx')
    result = { fileId: ++excelRegistrations === 1 ? 'excel-expired' : 'excel-1' }
  } else if (path === '/api/file/upload') {
    assert.equal(req.headers()['content-type'], 'application/octet-stream')
    assert.equal(req.postDataBuffer().toString(), 'workbook')
    if (fields.fileId === 'excel-expired') {
      if (++oldExcelAttempts === 1) {
        errorCode = 207; errorMsg = '文件服务暂时不可用'
      } else {
        errorCode = 204; errorMsg = '文件上传登记已过期，请重新登记'
      }
    } else {
      assert.equal(fields.fileId, 'excel-1')
      uploaded = true; result = { fileId: 'excel-1' }
    }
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
    const sheet = (name, page = 1, pageSize = 50) => ({
      name, totalRows: 121, colCount: 12, currentPage: page, totalPages: Math.ceil(121 / pageSize), pageSize,
      columns: ['名称', ...Array.from({ length: 11 }, (_, i) => `字段 ${i + 1} 的完整说明标题`)],
      data: Array.from({ length: Math.min(pageSize, 121 - (page - 1) * pageSize) }, (_, i) =>
        [i ? `${name}-${page}/${i + 1}` : `${name}-${page}`, ...Array(10).fill('区域进度与工作安排明细说明'), String(i + 10)]),
    })
    result = { fileId: 'excel-1', fileName: '样例.xlsx', fileSize: 8, fileExt: 'xlsx', excelData: { sheets: fields.sheetName ? [sheet(fields.sheetName, fields.page, fields.pageSize)] : [sheet('明细'), sheet('统计')] } }
  } else if (path === '/api/file/download') {
    await route.fulfill({ contentType: 'application/octet-stream', body: 'workbook' }); return
  } else if (path === '/api/file/sqlite-1' && req.method() === 'DELETE') {
    if (connections.size) { errorCode = 208; errorMsg = '请先断开 SQLite 连接再删除文件' }
    else sqlite = false
  } else if (path === '/api/db/connect') {
    assert.equal(connections.size, 0, '建立新连接前必须断开旧连接')
    if (fields.database.type === 'MySQL') {
      assert.equal(fields.database.MySQL.port, 3306)
      assert.equal(fields.database.MySQL.password, mysqlPassword)
    } else {
      assert.equal(fields.database.SQLite.fileId, 'sqlite-1')
      assert.equal(fields.database.SQLite.readonly, false)
    }
    if (failures > 0) {
      failures--
      status = 502; errorCode = 703; errorMsg = '数据库服务暂时不可用'
    } else {
      const id = `connection-${++seq}`; connections.add(id); result = { connectionId: id }
    }
  } else if (path.startsWith('/api/db/') && !connections.has(fields.connectionId)) {
    errorCode = 301; errorMsg = '数据库连接不可用'
  } else if (path === '/api/db/tables') result = { tableList: emptyTables ? [] : ['sales', 'products'] }
  else if (path === '/api/db/connection/status') extra = { tempTables: modified ? ['sales'] : [], hasModifications: modified }
  else if (path === '/api/db/table/data') {
    assert.equal(typeof fields.forceOriginal, 'boolean')
    const { pageNumber, pageSize } = fields
    const totalRows = modified && fields.tableName === 'sales' && !fields.forceOriginal ? 100 : 1
    const offset = (pageNumber - 1) * pageSize
    assert.ok(offset >= 0 && offset < totalRows)
    result = {
      tableSchema: { columnInfo: [{ name: 'id', type: 'INTEGER' }, { name: 'title', type: 'TEXT' }] },
      tableData: {
        totalRows, currentPage: pageNumber, totalPages: Math.ceil(totalRows / pageSize), pageSize,
        rows: Array.from({ length: Math.min(pageSize, totalRows - offset) }, (_, i) => ({
          cells: [String(42 + offset + i), offset + i ? 'item-' + (offset + i + 1) : `${fields.tableName}-${fields.forceOriginal ? 'original' : 'backup'}`],
        })),
      },
    }
  } else if (path === '/api/db/disconnect') {
    if (disconnectFailure) {
      disconnectFailure = false
      status = 502; errorCode = 703; errorMsg = '数据库服务暂时不可用'
    } else connections.delete(fields.connectionId)
  }
  else throw new Error(`意外请求 ${path}`)
  await route.fulfill({ status, contentType: 'application/json', body: JSON.stringify({ requestId: fields.requestId, errorCode, errorMsg, result, ...extra }) })
})
const go = async route => { await page.evaluate(route => { location.hash = '/' + route }, route) }
async function connectMySql() {
  await page.getByLabel('主机地址', { exact: true }).fill('mysql-service')
  await page.getByLabel('数据库名称', { exact: true }).fill('sales')
  await page.getByLabel('用户名', { exact: true }).fill('reader')
  await page.locator('input[type=password]').fill(mysqlPassword)
  await page.getByRole('button', { name: '连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
}

async function dragLeft(locator, x) {
  const box = await locator.boundingBox()
  const y = box.y + box.height / 2
  await page.mouse.move(box.x + box.width / 2, y)
  await page.mouse.down()
  await page.mouse.move(x, y, { steps: 12 })
  await page.mouse.up()
}

try {
  await page.goto(base)
  await page.getByRole('button', { name: '选择文件', exact: true }).waitFor()
  assert.equal(await page.getByRole('button', { name: '选择文件', exact: true }).isEnabled(), true)
  const dataArea = page.getByRole('complementary', { name: '数据区' })
  const choose = await page.getByRole('button', { name: '选择文件', exact: true }).boundingBox()
  const existing = await page.getByRole('button', { name: '从我的文件中选择', exact: true }).boundingBox()
  const area = await dataArea.boundingBox()
  assert.equal(choose.width, existing.width)
  assert.equal(choose.height, existing.height)
  assert.ok(choose.y > area.y + area.height / 2 - 30, '上传操作应在数据面板中部')

  const dataDivider = page.getByRole('separator', { name: '调整数据区宽度' })
  await dataDivider.hover()
  assert.equal(await dataDivider.evaluate(el => getComputedStyle(el).outlineStyle), 'none')
  await page.waitForFunction(() => getComputedStyle(document.querySelector('.workbench-divider'), '::after').opacity === '1')
  await page.getByRole('button', { name: '收起数据区' }).click()
  await dataArea.waitFor({ state: 'hidden' })
  await page.getByRole('button', { name: '展开数据区' }).click()
  await dataDivider.waitFor()
  const sidebarDivider = page.getByRole('separator', { name: '调整侧栏宽度' })
  const sidebar = page.getByRole('complementary', { name: '侧栏' })
  const sidebarStart = await sidebar.boundingBox()
  await dragLeft(sidebarDivider, sidebarStart.width + 60)
  assert.equal((await sidebar.boundingBox()).width, sidebarStart.width)
  await dragLeft(sidebarDivider, 185)
  const narrowed = (await sidebar.boundingBox()).width
  assert.ok(narrowed < sidebarStart.width)
  await dragLeft(sidebarDivider, 260)
  assert.equal((await sidebar.boundingBox()).width, sidebarStart.width)
  await dragLeft(sidebarDivider, 100)
  await page.getByRole('button', { name: '展开侧栏' }).click()
  await page.waitForFunction(() => document.querySelector('.app-sidebar').getBoundingClientRect().width === 240)
  await page.getByRole('button', { name: '用户菜单' }).click()
  const menu = page.getByRole('menu')
  await menu.getByRole('menuitemradio', { name: '跟随系统' }).waitFor()
  assert.equal(await menu.getByText('主题', { exact: true }).count(), 0)
  await menu.getByRole('menuitemradio', { name: '浅色' }).click()
  const lineColor = () => dataDivider.evaluate(el => getComputedStyle(el, '::after').backgroundColor)
  await dataDivider.hover()
  const lightLine = await lineColor()
  await page.getByRole('button', { name: '用户菜单' }).click()
  await menu.getByRole('menuitemradio', { name: '深色' }).click()
  await dataDivider.hover()
  assert.notEqual(await lineColor(), lightLine)

  await page.locator('input[type=file]').first().setInputFiles({ name: '样例.xlsx', mimeType: 'application/vnd.openxmlformats-officedocument.spreadsheetml.sheet', buffer: Buffer.from('workbook') })
  // 上传失败后沿用登记，登记过期后下一次重试自动申请新 ID。
  await page.getByText('文件服务暂时不可用', { exact: true }).waitFor()
  await page.getByRole('button', { name: '重试', exact: true }).click()
  await page.getByText('文件上传登记已过期，请重新登记', { exact: true }).waitFor()
  await page.getByRole('button', { name: '重试', exact: true }).click()
  await page.getByText('明细-1', { exact: true }).waitFor()
  assert.equal(excelRegistrations, 2)
  assert.equal(oldExcelAttempts, 2)
  previewFailure = true
  await page.getByRole('button', { name: '下一页', exact: true }).click()
  await page.getByText('服务暂时忙，请重试', { exact: true }).waitFor()
  await page.getByRole('button', { name: '重试', exact: true }).click()
  await page.getByText('明细-2', { exact: true }).waitFor()
  await page.getByRole('tab', { name: '统计', exact: true }).click()
  await page.getByText('统计-1', { exact: true }).waitFor()
  const mainBox = await page.getByRole('main').boundingBox()
  await dragLeft(dataDivider, mainBox.x + 35)
  await page.getByRole('button', { name: '退出全屏视图' }).waitFor()
  await page.waitForFunction(() => document.querySelector('.app-sidebar').getBoundingClientRect().width === 0)
  await page.getByText('展开对话', { exact: true }).waitFor()

  for (const name of ['展开对话', '收起对话']) {
    const toggle = page.getByRole('button', { name, exact: true })
    const bounds = await toggle.boundingBox()
    const pane = await page.locator('.workbench-chat').boundingBox()
    assert.ok(Math.abs(bounds.x + bounds.width / 2 - pane.x - pane.width / 2) < 1)
    await toggle.click()
  }
  const tableRegion = page.getByRole('region', { name: '工作表数据' })
  const tableRows = tableRegion.locator('tbody tr')
  const scrollBar = page.getByRole('slider', { name: '横向滚动表格' })
  assert.equal(await tableRows.count(), 50)
  assert.equal(await tableRows.first().locator('td').last().evaluate(el => getComputedStyle(el).textAlign), 'left')
  const sliderBox = await scrollBar.boundingBox()
  assert.equal(sliderBox.height, 8)
  await tableRegion.evaluate(el => { el.scrollTop = el.scrollHeight })
  assert.deepEqual(await scrollBar.boundingBox(), sliderBox)
  const gripY = sliderBox.y + sliderBox.height / 2
  await page.mouse.move(sliderBox.x + 90, gripY)
  await page.mouse.down()
  assert.equal(await tableRegion.evaluate(el => el.scrollLeft), 0, '加长后的滑块可从左端较宽区域抓住')
  await page.mouse.move(sliderBox.x + sliderBox.width - 1, gripY, { steps: 10 })
  await page.mouse.up()
  await page.waitForFunction(() => {
    const el = document.querySelector('[aria-label="工作表数据"]')
    return Math.abs(el.scrollWidth - el.clientWidth - el.scrollLeft) < 2
  })
  await scrollBar.focus()
  await page.keyboard.press('End')
  await page.waitForFunction(() => document.querySelector('[aria-label="工作表数据"]').scrollLeft > 0)

  const rowCount = page.getByLabel('每页行数')
  await rowCount.fill('20')
  await rowCount.press('Enter')
  await page.waitForFunction(() => document.querySelectorAll('[aria-label="工作表数据"] tbody tr').length === 20)
  assert.ok(requests.some(({ path, fields }) => path === '/api/file/preview' && fields.pageSize === 20 && fields.page === 1))

  const pageNumber = page.getByLabel('当前页码')
  await pageNumber.fill('3')
  await pageNumber.press('Enter')
  await page.getByText('统计-3', { exact: true }).waitFor()
  assert.equal(await tableRows.count(), 20)
  assert.ok(requests.some(({ path, fields }) => path === '/api/file/preview' && fields.pageSize === 20 && fields.page === 3))

  await page.getByRole('button', { name: '退出全屏视图' }).click()
  await dataDivider.waitFor()
  await page.getByText('统计-3', { exact: true }).waitFor()

  await page.getByRole('button', { name: '更换文件', exact: true }).click()
  await page.getByRole('button', { name: '从我的文件中选择', exact: true }).click()
  await page.getByRole('button', { name: /样例.xlsx/ }).click()
  await page.getByText('明细-1', { exact: true }).waitFor()
  await page.reload()
  await page.getByText('明细-1', { exact: true }).waitFor()
  assert.ok(page.url().includes('open=chat-'))
  assert.equal(mappedFiles.get('chat-1'), 'excel-1')
  await go('files')
  const search = page.getByRole('textbox', { name: '搜索文件' })
  const fileList = page.getByRole('table')
  await fileList.waitFor()
  const [searchBox, listBox] = await Promise.all([search.boundingBox(), fileList.boundingBox()])
  assert.ok(Math.abs(searchBox.x + searchBox.width - listBox.x - listBox.width) <= 2)

  const download = page.waitForEvent('download')
  await page.getByRole('button', { name: '下载 样例.xlsx', exact: true }).click()
  assert.equal((await download).suggestedFilename(), '样例.xlsx')
  assert.equal(await page.getByRole('button', { name: '删除 样例.xlsx', exact: true }).isDisabled(), false)
  await go('db?open=legacy')
  await page.locator('.page-header').getByText('请确认原数据库后连接。连接成功后将固定数据源。').waitFor()
  await page.getByRole('combobox', { name: '选择模型' }).click()
  const selected = page.getByRole('option').first()
  await selected.waitFor()
  assert.ok(await selected.evaluate(item => {
    const row = item.getBoundingClientRect(), check = item.querySelector('svg').getBoundingClientRect()
    return Math.abs(row.y + row.height / 2 - check.y - check.height / 2) < 1
  }))
  await page.keyboard.press('Escape')
  await page.getByRole('button', { name: '收起数据区' }).click()
  const resend = page.getByRole('button', { name: '重新发送', exact: true }).first()
  await resend.click()
  await page.getByText('请先连接原数据库，再重新发送。').waitFor()
  assert.ok(!requests.some(r => r.path === '/api/ai/sendStreamMessage'))
  await connectMySql()
  assert.equal(await page.evaluate(value => JSON.stringify([localStorage, sessionStorage]).includes(value), mysqlPassword), false)
  connections.clear()
  await page.evaluate(() => sessionStorage.clear())
  await page.goto(base + '/#/db')
  await page.reload()
  await page.getByLabel('数据库密码', { exact: true }).fill(mysqlPassword)
  assert.equal(seq, 1)
  await page.getByRole('button', { name: '重新连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  await resend.click()
  await page.getByText('重发成功', { exact: true }).waitFor()
  await page.getByLabel('输入消息').fill('批量新增')
  await page.getByRole('button', { name: '发送消息', exact: true }).click()
  const confirm = page.getByRole('button', { name: '确认执行', exact: true })
  await confirm.click()
  await page.getByRole('log').getByRole('alert').getByText(/外键校验失败/).waitFor()
  await page.getByRole('button', { name: '重新生成计划' }).click()
  await confirm.waitFor()
  assert.deepEqual(requests.filter(r => r.path === '/api/ai/sendStreamMessage').map(r => r.fields.message),
    ['历史问题', '批量新增', '确认执行 message-1-2-3-4', '批量新增'])
  const tableColumns = page.getByLabel('切换数据表')
  const refreshDb = page.getByRole('button', { name: '刷新数据', exact: true })
  const disconnectDb = page.getByRole('button', { name: '断开连接', exact: true })
  const [toolbarBox, refreshBox, disconnectBox] = await Promise.all([
    tableColumns.locator('..').boundingBox(), refreshDb.boundingBox(), disconnectDb.boundingBox(),
  ])
  assert.ok(refreshBox.x > toolbarBox.x + toolbarBox.width / 2)
  assert.ok(Math.abs(disconnectBox.x + disconnectBox.width - toolbarBox.x - toolbarBox.width) <= 2)
  assert.equal(await page.getByRole('columnheader', { name: 'id', exact: true }).evaluate(el => getComputedStyle(el).textAlign), 'left')
  assert.equal(await page.getByRole('cell', { name: '42', exact: true }).evaluate(el => getComputedStyle(el).textAlign), 'left')
  assert.equal(await page.getByText('预览第一页，最多显示 50 行。', { exact: true }).count(), 0)
  await page.getByLabel('切换数据表').selectOption('products')
  await page.getByText('products-backup', { exact: true }).waitFor()
  emptyTables = true
  await page.getByRole('button', { name: '刷新数据', exact: true }).click()
  await page.getByText('数据库中没有数据表', { exact: true }).waitFor()
  emptyTables = false
  await page.getByRole('button', { name: '刷新数据', exact: true }).click()
  await page.getByText('products-backup', { exact: true }).waitFor()
  // 取消切换时保留原连接和工作副本。
  cancelSwitch = true
  await page.getByRole('button', { name: '切换连接', exact: true }).click()
  cancelSwitch = false
  await page.getByText('products-backup', { exact: true }).waitFor()
  assert.deepEqual([...connections], ['connection-2'])
  await go('files')
  await page.getByRole('textbox', { name: '搜索文件' }).waitFor()
  await go('db')
  await page.getByText('当前数据库连接', { exact: true }).waitFor()
  disconnectFailure = true
  await page.getByRole('button', { name: '切换连接', exact: true }).click()
  await page.getByText('数据库服务暂时不可用', { exact: true }).waitFor()
  assert.deepEqual([...connections], ['connection-2'])
  await page.getByRole('button', { name: '切换连接', exact: true }).click()
  await page.getByRole('tab', { name: 'SQLite', exact: true }).click()
  await page.getByText('还没有 SQLite 文件', { exact: true }).waitFor()
  await page.getByRole('button', { name: '上传新文件', exact: true }).click()
  await page.locator('input[type=file]').setInputFiles({ name: '样例.db', mimeType: 'application/octet-stream', buffer: Buffer.from('sqlite') })
  await page.getByRole('button', { name: '上传', exact: true }).click()
  await page.getByRole('button', { name: '已上传', exact: true }).waitFor()
  assert.equal(connections.size, 0)
  assert.equal(seq, 2)
  modified = true
  await page.getByRole('button', { name: '连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  await page.getByText('共 100 行').waitFor()
  await page.getByRole('button', { name: '下一页' }).click()
  await page.getByText('item-100', { exact: true }).waitFor()
  assert.equal(await page.locator('tbody tr').first().locator('td').first().innerText(), '51')
  assert.ok(await page.getByRole('button', { name: '下一页' }).isDisabled())
  await page.getByRole('button', { name: '原表', exact: true }).click()
  await page.getByText('sales-original').waitFor()
  assert.equal(await page.getByLabel('当前页码').inputValue(), '1')
  await page.getByRole('button', { name: '备份表', exact: true }).click()
  await page.getByText('共 100 行').waitFor()
  await page.getByLabel('每页行数').fill('100')
  await page.getByLabel('每页行数').press('Enter')
  await page.getByText('item-100', { exact: true }).waitFor()
  assert.equal(await page.locator('tbody tr').count(), 100)
  // 刷新页面后继续使用同一 SQLite 连接，避免生成占用同一个文件的第二条连接。
  await page.reload()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  assert.equal(seq, 3)
  assert.equal(await page.getByText("样例.db", { exact: true }).count(), 0)
  // 换登录会话后仅凭 SQLite 文件 ID 恢复，失败三次后由用户手动重试。
  connections.clear()
  failures = 3
  await page.evaluate(() => sessionStorage.clear())
  const countConnects = () => requests.filter(r => r.path === '/api/db/connect').length
  const before = countConnects()
  await page.reload()
  await page.getByText(/连接失败（已尝试 3 次）/).waitFor()
  assert.equal(countConnects() - before, 3)
  assert.equal(await page.getByText(/sqlite-1/).count(), 0)
  await page.getByRole('button', { name: '重新连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  // 从 SQLite 表单选择已上传的 .db，列表排除 Excel，连接时复用已有文件 ID。
  await page.getByRole('button', { name: '切换连接', exact: true }).click()
  await page.getByRole('tab', { name: 'SQLite', exact: true }).click()
  const savedSqlite = page.getByRole('combobox', { name: 'SQLite 文件', exact: true })
  await savedSqlite.locator('option[value="sqlite-1"]').waitFor({ state: 'attached' })
  assert.deepEqual(await savedSqlite.locator('option').evaluateAll(options => options.map(option => option.value)), ['', 'sqlite-1'])
  assert.equal(await page.getByRole('button', { name: '连接', exact: true }).isEnabled(), false)
  await savedSqlite.selectOption('sqlite-1')
  await page.getByRole('button', { name: '连接', exact: true }).click()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  assert.equal(seq, 5)
  assert.equal(requests.filter(({ path }) => path === '/api/file/sqlite/upload').length, 1)
  await page.getByRole('button', { name: '原表', exact: true }).click()
  await page.getByText('sales-original', { exact: true }).waitFor()
  await go('files')
  await page.getByRole('button', { name: '预览 样例.db', exact: true }).click()
  await page.getByText('当前数据库连接', { exact: true }).waitFor()
  assert.equal(connections.size, 1)
  assert.equal(seq, 5)
  await page.getByRole('button', { name: '切换到此 SQLite', exact: true }).click()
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
  // 服务端回收空闲连接后，刷新数据即可回到连接表单。
  await go('db')
  mysqlPassword = ''
  await connectMySql()
  connections.delete(`connection-${seq}`)
  await refreshDb.click()
  await page.getByText('数据库连接已失效，请重新连接。', { exact: true }).waitFor()
  await page.getByText('sales-backup', { exact: true }).waitFor()
  await go('history')
  await page.getByText('还没有历史会话', { exact: true }).waitFor()
  await page.setViewportSize({ width: 390, height: 844 })
  await go('excel')
  await page.getByRole('button', { name: '数据', exact: true }).click()
  await page.getByRole('button', { name: '选择文件', exact: true }).waitFor({ state: 'visible' })
  assert.ok(requests.some(item => item.path === '/api/ai/models'))
  await go('profile')
  await page.getByRole('button', { name: '深色', exact: true }).click()
  assert.equal(await page.locator('html').evaluate(el => el.classList.contains('dark')), true)
  // 退出失败留在个人中心，用户重试成功后才结束本地登录。
  logoutFailure = true
  await page.getByRole('button', { name: '退出登录', exact: true }).click()
  await page.getByText('退出登录失败。网关无法调用用户服务', { exact: true }).waitFor()
  assert.equal(await page.evaluate(() => localStorage.getItem('chat2data.session')), 'test-session')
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
  console.log('PASS Excel 上传登记过期重试/分页/换表/下载、分栏交互、数据库预览对齐/切换/断开失败重试/空闲回收、SQLite 选择已上传文件/上传新文件/刷新恢复/断连删除、预览失败重试、文件详情、移动端入口、主题、退出失败重试、密码登录、会话失效')
} finally { await browser.close() }
