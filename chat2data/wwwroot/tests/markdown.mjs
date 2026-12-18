// 使用模拟会话验证渲染和复制，参数与 frontend-flows.mjs 相同。
import { readFile } from "node:fs/promises"
import assert from "node:assert/strict"
const [base, modulePath, executablePath] = process.argv.slice(2)
const { chromium } = await import(modulePath || "playwright")
const browser = await chromium.launch({ executablePath })
const content = [
  "这是回答正文。", "", "## 验证结果", "", "| 项目 | 结果 |", "| --- | ---: |", "| 构建 | **通过** |", "",
  "```sql", "SELECT 1;", "```", "",
  "```mermaid", "flowchart LR", "A[源程序] --> B[语法分析]", "```", "",
  "$x^2$", "", "- [x] 完成", "", "[无效链接](javascript:alert(1))",
].join("\n")
try {
  const page = await browser.newPage({ permissions: ["clipboard-read", "clipboard-write"] })
  page.setDefaultTimeout(10000)
  const errors = [], sent = []
  page.on("dialog", dialog => { errors.push(dialog.message()); void dialog.dismiss() })
  page.on("pageerror", (error) => errors.push(error.message))
  page.on("console", (message) => { if (message.type() === "error") errors.push(message.text()) })
  await page.addInitScript(() => localStorage.setItem("chat2data.session", "mock"))
  await page.route("**/api/**", (route) => {
    const request = route.request()
    const requestId = request.postDataJSON()?.requestId ?? new URL(request.url()).searchParams.get("requestId")
    if (request.url().endsWith("/ai/sendStreamMessage")) {
      sent.push(request.postDataJSON().message)
      const data = [{ name: "键盘", value: 268 }, { name: "鼠标", value: 129.8 }, { name: "水杯", value: 88 }, { name: "笔记本", value: 35 }]
      const charts = ["bar", "pie"].map(type => ({ type, title: "商品单价对比", data }))
      const frame = { content: "查询完成", analysisResult: { charts } }
      return route.fulfill({ contentType: "text/event-stream", body: "data: " + JSON.stringify(frame) + "\n\ndata: [DONE]\n\n" })
    }
    const result = {
      fileId: "test", fileName: "测试.xlsx", excelData: { sheets: [] },
      userInfo: { userId: "test", nickname: "预览", email: "test@example.com" },
      chatSessionLists: [{ chatSessionId: "test", sessionType: "plain", title: "示例", updatedAt: Date.now(), messageCount: 2 }], modelList: [{ modelName: "test", modelConfigId: "test" }],
      messageList: [
        { id: "q", role: "user", content: "检查结果", timestamp: Date.now() },
        { id: "a", role: "assistant", content },
      ],
    }
    return route.fulfill({ json: { requestId, errorCode: 0, errorMsg: "", result } })
  })
  await page.goto(base + "/#/plain?open=test")
  const md = page.locator("article .md-body").first()
  await md.locator(".md-diagram .node").first().waitFor()
  assert.equal(await md.locator(".katex").count(), 1)
  assert.equal(await md.locator("a[href^='javascript:']").count(), 0)
  const checkChat = async () => {
    const main = await page.getByRole("main").boundingBox()
    const nav = await page.getByRole("navigation", { name: "对话导航" }).boundingBox()
    assert.ok(nav.x >= main.x && nav.x - main.x < 10, "导航应靠近聊天区左边缘")
    const sizes = await page.evaluate(() => {
      const input = document.querySelector(".composer .cm-content")
      return [input, document.querySelector(".question > div"), document.querySelector(".md-body > p")]
        .map(el => getComputedStyle(el).fontSize).concat(getComputedStyle(input.querySelector(".cm-placeholder") ?? input).fontSize)
    })
    assert.equal(new Set(sizes).size, 1, sizes.join(", "))
    return sizes[0]
  }
  await page.setViewportSize({ width: 1920, height: 955 })
  assert.equal(await checkChat(), "14px")
  const actions = page.locator(".question-actions")
  assert.equal(await actions.evaluate(el => getComputedStyle(el).opacity), "0")
  await page.locator(".question").hover()
  assert.equal(await actions.evaluate(el => getComputedStyle(el).opacity), "1")
  for (const [label, text] of [["提问", "检查结果"], ["表格", "项目\t结果\n构建\t通过"], ["代码", "SELECT 1;"]]) {
    await page.getByLabel("复制" + label, { exact: true }).click()
    assert.equal(await page.evaluate(() => navigator.clipboard.readText()), text)
  }
  for (const label of ["表格", "图表", "代码"]) {
    await page.getByLabel("展开" + label).click()
    await page.getByRole("dialog", { name: label }).waitFor()
    await page.keyboard.press("Escape")
    await page.getByRole("dialog").waitFor({ state: "hidden" })
  }
  await page.getByLabel("图表操作").click()
  await page.getByRole("menuitem", { name: "复制图表源码" }).click()
  assert.match(await page.evaluate(() => navigator.clipboard.readText()), /^flowchart LR/)
  // 局域网 HTTP 没有 Clipboard API，菜单和全屏对话框中的选区复制也应可用。
  await page.evaluate(() => navigator.clipboard.writeText("before"))
  await page.evaluate(() => Object.defineProperty(navigator, "clipboard", { value: undefined, configurable: true }))
  await page.getByLabel("展开图表").click()
  const full = page.getByRole("dialog", { name: "图表" })
  await full.locator(".node").first().waitFor()
  await full.getByLabel("图表操作").click()
  await page.getByRole("menuitem", { name: "复制图表源码" }).click()
  await page.evaluate(() => Reflect.deleteProperty(navigator, "clipboard"))
  assert.match(await page.evaluate(() => navigator.clipboard.readText()), /^flowchart LR/)
  await full.getByLabel("关闭全屏").click()
  for (const [label, ext] of [["下载图表源码", "mmd"], ["下载 SVG", "svg"]]) {
    await page.getByLabel("图表操作").click()
    const downloading = page.waitForEvent("download")
    await page.getByText(label, { exact: true }).click()
    const download = await downloading
    assert.equal(download.suggestedFilename(), "diagram." + ext)
    const file = await readFile(await download.path(), "utf8")
    assert.ok(file.includes("源程序"))
    if (ext === "svg") assert.ok(await page.evaluate(xml => !new DOMParser().parseFromString(xml, "image/svg+xml").querySelector("parsererror"), file))
  }
  const diagram = md.locator(".md-diagram svg[viewBox]").first()
  assert.ok(await diagram.evaluate(el => el.dispatchEvent(new WheelEvent("wheel", { deltaY: 80, bubbles: true, cancelable: true }))))
  await page.getByLabel("输入消息").fill("**预览粗体**")
  const editor = page.getByLabel("输入消息")
  await editor.locator(".draft-strong").first().waitFor()
  assert.equal(await editor.innerText(), "预览粗体")
  await page.getByRole("button", { name: "编辑 Markdown 源码" }).click()
  assert.equal(await editor.innerText(), "**预览粗体**")
  await page.getByRole("button", { name: "实时渲染" }).click()
  await page.getByLabel("输入消息").fill("")
  await editor.pressSequentially("## Sales")
  await editor.locator(".draft-h2").first().waitFor()
  await editor.press("Shift+Enter")
  await editor.pressSequentially("**12**")
  await editor.locator(".draft-strong").first().waitFor()
  await editor.press("End")
  const ime = await page.context().newCDPSession(page)
  await ime.send("Input.imeSetComposition", { text: "测试", selectionStart: 2, selectionEnd: 2 })
  await editor.dispatchEvent("keydown", { key: "Enter", isComposing: true })
  await ime.send("Input.insertText", { text: "测试" })
  assert.deepEqual(sent, [])
  await editor.press("ArrowLeft")
  await editor.press("x")
  assert.match(await editor.innerText(), /测x试/)
  await editor.press("Control+z")
  assert.ok(!(await editor.innerText()).includes("x"))
  await editor.fill("")
  await page.getByRole("button", { name: "重新发送" }).click()
  await page.getByText("查询完成").waitFor()
  assert.deepEqual(sent, ["检查结果"])
  await page.setViewportSize({ width: 375, height: 800 })
  await page.emulateMedia({ colorScheme: "dark" })
  await page.waitForFunction(() => document.documentElement.classList.contains("dark"))
  assert.ok(await md.evaluate((el) => el.scrollWidth <= el.clientWidth))
  await checkChat()
  await page.evaluate(() => localStorage.setItem("chat2data.fontSize", "18"))
  await page.reload()
  await md.locator("p").first().waitFor()
  assert.equal(await checkChat(), "18px")
  await page.setViewportSize({ width: 1600, height: 950 })
  await page.goto(base + "/#/excel?open=test")
  await page.getByLabel("收起数据区").click()
  await page.getByLabel("展开数据区").waitFor()
  const table = "商品 | 单价 | 数量\n--- | ---: | ---:\n鼠标 | 129.8 | 2\n键盘 | 268 | 1"
  const composer = page.locator(".composer")
  await page.getByLabel("输入消息").fill(table)
  await composer.locator("table").waitFor()
  await composer.getByRole("button", { name: "柱状图" }).click()
  await composer.locator(".recharts-bar").waitFor()
  await composer.getByLabel("图表数值列").selectOption("2")
  await composer.getByRole("button", { name: "饼图" }).click()
  await composer.locator(".recharts-pie").waitFor()
  await composer.getByText("66.7%").waitFor()
  if (process.env.CAPTURE) await composer.screenshot({ path: "/tmp/c2d-editor.png" })
  await page.getByRole("button", { name: "发送消息", exact: true }).click()
  await page.locator(".question table").waitFor()
  assert.equal(sent.at(-1), table)
  await page.locator("figure .recharts-bar").waitFor()
  await page.locator("figure .recharts-pie").waitFor()
  assert.equal(await page.getByRole("tab", { name: "结果分析" }).getAttribute("aria-selected"), "true")
  if (process.env.CAPTURE) await page.locator("aside[aria-label=数据区]").screenshot({ path: "/tmp/c2d-charts.png" })
  await page.setViewportSize({ width: 390, height: 820 })
  await page.getByRole("navigation", { name: "移动端标签" }).getByText("对话").click()
  await page.getByLabel("输入消息").fill("再绘制图表")
  await page.getByLabel("输入消息").press("Enter")
  await page.locator("figure .recharts-pie").waitFor()
  await page.goto(base + "/#/profile")
  await page.getByText("最长连续天数").waitFor()
  await page.getByRole("button", { name: "每周", exact: true }).click()
  await page.getByRole("button", { name: "累计总量", exact: true }).click()
  await page.getByRole("button", { name: "每天", exact: true }).click()
  await page.setViewportSize({ width: 1440, height: 940 })
  if (process.env.CAPTURE) await page.getByRole("region", { name: "个人资料" }).screenshot({ path: "/tmp/c2d-profile.png" })
  const profile = page.getByRole("region", { name: "个人资料" })
  assert.equal(await profile.locator("svg text").textContent(), "预")
  assert.equal(await profile.locator("input[type=file]").count(), 0)
  assert.ok(!(await profile.innerText()).includes("@test"))
  assert.ok((await profile.locator("dl").boundingBox()).width < (await profile.boundingBox()).width * .8)
  assert.deepEqual(errors, [])
  console.log("Markdown 浏览器回归通过")
} finally {
  await browser.close()
}
