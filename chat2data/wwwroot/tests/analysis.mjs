// 用真实页面和模拟 SSE 验证逐键编辑、前后端图表合并及会话恢复。
import assert from "node:assert/strict"
const [base, modulePath, executablePath] = process.argv.slice(2)
const { chromium } = await import(modulePath || "playwright")
const browser = await chromium.launch({ executablePath })
const page = await browser.newPage({ viewport: { width: 1620, height: 900 } })
page.setDefaultTimeout(6500)
const errors = [], sent = []
page.on("pageerror", error => errors.push(error.message))
const table = [
  "| 比赛类型 | 条目次数 | 涉及记录 |", "| --- | ---: | ---: |",
  "| 计算机 | 87 | 62 |", "| 数学 | 43 | 36 |", "| 创新 | 40 | 35 |", "| 机器人 | 34 | 28 |",
  "| 英语 | 9 | 9 |", "| 设计 | 7 | 7 |", "| **合计** | **220** | — |",
].join("\n")
const chart = { type: "pie", title: "销量", data: [{ name: "A", value: 87 }, { name: "B", value: 43 }] }
const combined = table + '\n\n```chart\n' + JSON.stringify(chart) + '\n```\n\n地区 | 增幅\n---|---\n上海|12.5%\n浙江|7.5%\n总计|20%'
const frames = [
  [{ content: table.slice(0, 30) }, { content: table.slice(30) }, { analysisResult: { charts: [] } }],
  [{ content: combined }, { analysisResult: { charts: [chart] } }],
  [{ content: "只有文字" }],
]
try {
  await page.addInitScript(() => localStorage.setItem("chat2data.session", "mock"))
  await page.route("**/api/**", route => {
    const req = route.request()
    const args = req.postDataJSON() ?? Object.fromEntries(new URL(req.url()).searchParams)
    if (req.url().endsWith("sendStreamMessage")) {
      const next = frames[sent.length]
      sent.push(args.message)
      return route.fulfill({ contentType: "text/event-stream", body: next.map(f => "data: " + JSON.stringify(f) + "\n\n").join("") + "data: [DONE]\n\n" })
    }
    const result = {
      userInfo: { userId: "test", nickname: "Yuki", email: "test@example.com" },
      fileId: "test", fileName: "测试.xlsx", excelData: { sheets: [] },
      chatSessionLists: [], modelList: [{ modelName: "test", modelConfigId: "test" }],
      messageList: sent.flatMap((question, i) => [
        { id: "q"+i, role: "user", content: question },
        { id: "a"+i, role: "assistant", content: frames[i].map(f => f.content ?? "").join(""), analysisResult: frames[i].at(-1).analysisResult },
      ]),
    }
    return route.fulfill({ json: { requestId: args.requestId, errorCode: 0, errorMsg: "", result } })
  })
  await page.goto(base + "/#/excel?open=test")
  const input = page.getByLabel("输入消息")
  const composer = page.locator(".composer")
  const side = page.locator("aside[aria-label=数据区]")
  // 经浏览器剪贴板粘贴，覆盖局域网 HTTP 页面。
  async function paste(text) {
    await page.evaluate(value => {
      const buffer = document.createElement("textarea")
      document.body.append(buffer)
      buffer.value = value
      buffer.select()
      if (!document.execCommand("copy")) throw Error("测试复制失败")
      buffer.remove()
    }, text)
    await input.click()
    await page.keyboard.press("Control+v")
  }
  await paste("商品\t销量\r\n键盘\t3\r\n鼠标\t8\r\n")
  await input.locator("table").waitFor()
  await input.getByText("鼠标", { exact: true }).waitFor()
  await input.press("Control+z")
  await input.locator("table").waitFor({ state: "detached" })
  await paste('```chart\n' + JSON.stringify(chart) + '\n```')
  await input.locator(".recharts-pie").waitFor()
  await input.press("Control+z")
  await input.locator(".recharts-pie").waitFor({ state: "detached" })
  await input.pressSequentially("- item")
  await input.locator(".draft-marker").waitFor()
  assert.match(await input.innerText(), /• item/)
  await input.press("Shift+Enter")
  await input.press("Shift+Enter")
  const rows = ["| Category | Qty |", "| --- | ---: |", "| A | 87 |", "| B | 43 |"]
  for (const row of rows) {
    await input.pressSequentially(row)
    if (row !== rows.at(-1)) await input.press("Shift+Enter")
  }
  await composer.getByRole("button", { name: "柱状图" }).click()
  await composer.locator(".recharts-bar").waitFor()
  await composer.getByRole("button", { name: "饼图" }).click()
  await composer.getByText("130", { exact: true }).waitFor()
  await page.getByLabel("收起数据区").click()
  await page.getByRole("button", { name: "发送消息", exact: true }).click()
  await side.locator("figure .recharts-bar").waitFor()
  assert.equal(sent[0], "- item\n\n" + rows.join("\n"))
  await side.getByRole("button", { name: "饼图" }).click()
  await side.getByText("220", { exact: true }).waitFor()
  await side.getByText("39.5%", { exact: true }).waitFor()
  assert.equal(await side.locator("li").count(), 6)
  assert.equal(await page.locator("article table").getByText("合计").count(), 1)
  await side.getByLabel("分析指标").selectOption("1")
  await side.getByText("177", { exact: true }).waitFor()
  await input.fill("合并图表")
  await input.press("Enter")
  await side.getByText("增幅 (%)").waitFor()
  assert.equal(await side.locator("figure").count(), 3)
  assert.equal(await side.getByText("后端结果").count(), 1)
  await input.fill("追问")
  await input.press("Enter")
  await page.getByText("只有文字").waitFor()
  await page.reload()
  await page.locator("article").last().getByText("只有文字").waitFor()
  await side.getByRole("tab", { name: "结果分析" }).click()
  await side.getByText("增幅 (%)").waitFor()
  assert.equal(await side.locator("figure").count(), 3)
  await side.getByLabel("分析记录").selectOption({ index: 1 })
  assert.equal(await side.locator("figure").count(), 1)
  assert.deepEqual(errors, [])
  console.log("PASS 逐键列表和表格、纯前端提取、汇总行、多指标、双来源去重、历史恢复")
} finally { await browser.close() }
