import * as Dialog from "@radix-ui/react-dialog"
import * as Menu from "@radix-ui/react-dropdown-menu"
import { Check, Copy, Download, Ellipsis, Maximize2, X } from "lucide-react"
import { useRef, useState, type ReactNode } from "react"
import { Streamdown, defaultRehypePlugins, defaultRemarkPlugins, type StreamdownProps } from "streamdown"
import { copyText } from "../lib/utils"
import { toast } from "../store/toast"
import { MarkdownTable } from "./MarkdownTable"
import { ChartRenderer } from "./ChartRenderer"
import "./markdown.css"

const { math, ...otherPlugins } = defaultRemarkPlugins
const remarkPlugins: StreamdownProps["remarkPlugins"] = [
  ...Object.values(otherPlugins),
  Array.isArray(math) ? [math[0], { singleDollarTextMath: true }] : math,
]

// 先过滤原始 HTML，再生成 KaTeX 节点，避免净化器移除公式布局和无障碍标记。
const { raw, sanitize, katex, harden } = defaultRehypePlugins
const rehypePlugins = [raw, sanitize, katex, harden]
const mermaid: StreamdownProps["mermaid"] = {
  config: {
    securityLevel: "strict", theme: "base", fontFamily: "system-ui, sans-serif", htmlLabels: false,
    flowchart: { curve: "rounded", htmlLabels: false, nodeSpacing: 48, rankSpacing: 68, padding: 25 },
  },
  errorComponent: ({ chart }) => <details><summary>流程图未能渲染，查看源码</summary><pre>{chart}</pre></details>,
}

type BlockProps = { children: ReactNode; kind: "table" | "code" | "diagram"; source?: string }
const labels = { table: "表格", code: "代码", diagram: "图表" }

function RichBlock({ children, kind, source = "" }: BlockProps) {
  const [expanded, setExpanded] = useState(false)
  const [copied, setCopied] = useState(false)
  const body = useRef<HTMLDivElement>(null)
  const fullBody = useRef<HTMLDivElement>(null)
  const label = labels[kind]

  async function copy() {
    const table = body.current?.querySelector("table")
    // 将可见单元格按行、列复制，粘贴至电子表格时保留结构。
    const text = table ? Array.from(table.rows, (row) =>
      Array.from(row.cells, (cell) => cell.innerText.replace(/[\r\n\t]+/g, " ")).join("\t")
    ).join("\n") : source
    try {
      await copyText(text)
      if (kind === "diagram") toast.success("已复制图表源码")
      setCopied(true)
      window.setTimeout(() => setCopied(false), 1500)
    } catch {
      toast.error("复制失败，请手动选择内容复制。")
    }
  }

  function saveFile(name: string, type: string, text: string) {
    const url = URL.createObjectURL(new Blob([text], { type }))
    const link = document.createElement("a")
    link.download = name
    link.href = url
    document.body.append(link)
    link.click()
    link.remove()
    window.setTimeout(() => URL.revokeObjectURL(url), 30000)
  }

  function download() {
    const svg = (expanded ? fullBody : body).current?.querySelector<SVGSVGElement>("[data-streamdown=mermaid-block] svg[viewBox]")
    if (!svg) return toast.info("请等待图表加载完成。")
    try {
      const exported = svg.cloneNode(true) as SVGSVGElement
      const { width, height } = svg.viewBox.baseVal
      exported.setAttribute("width", String(Math.ceil(width)))
      exported.setAttribute("height", String(Math.ceil(height)))
      exported.removeAttribute("style")
      exported.style.backgroundColor = getComputedStyle(document.body).backgroundColor
      const elements = svg.querySelectorAll("*")
      exported.querySelectorAll("*").forEach((element, i) => {
        if (!(element instanceof SVGElement || element instanceof HTMLElement)) return
        const styles = getComputedStyle(elements[i])
        for (const key of ["fill", "stroke", "color", "rx", "ry", "font-family", "font-size", "font-weight", "stroke-width"]) {
          const value = styles.getPropertyValue(key)
          if (value) element.style.setProperty(key, value, "important")
        }
      })
      saveFile("diagram.svg", "image/svg+xml;charset=utf-8", new XMLSerializer().serializeToString(exported))
    } catch {
      toast.error("SVG 导出失败，请下载图表源码。")
    }
  }

  // 在事件到达 Streamdown 的缩放监听器前拦截，保留浏览器的正常滚动。
  const wheel = kind === "diagram" ? (e: React.WheelEvent) => e.stopPropagation() : undefined
  const copyLabel = kind === "diagram" ? "复制图表源码" : "复制" + label
  const copyIcon = copied ? <Check /> : <Copy />
  const content = <div ref={body} onWheelCapture={wheel} className="md-scroll">{children}</div>
  const actions = (
    <div className="md-actions">
      {kind === "diagram" ? (
        <Menu.Root>
          <Menu.Trigger aria-label="图表操作" title="图表操作"><Ellipsis /></Menu.Trigger>
          <Menu.Portal>
            <Menu.Content align="end" sideOffset={5} className="diagram-menu rounded-xl border bg-popover p-1 text-sm shadow-float [&_svg]:size-4">
              <Menu.Item className="flex cursor-pointer items-center gap-2 rounded-lg p-2 outline-none data-[highlighted]:bg-accent" onSelect={copy}>{copyIcon}{copyLabel}</Menu.Item>
              <Menu.Item className="flex cursor-pointer items-center gap-2 rounded-lg p-2 outline-none data-[highlighted]:bg-accent" onSelect={() => saveFile("diagram.mmd", "text/plain;charset=utf-8", source)}><Download />下载图表源码</Menu.Item>
              <Menu.Item className="flex cursor-pointer items-center gap-2 rounded-lg p-2 outline-none data-[highlighted]:bg-accent" onSelect={download}><Download />下载 SVG</Menu.Item>
            </Menu.Content>
          </Menu.Portal>
        </Menu.Root>
      ) : <button type="button" title={copied ? "已复制" : copyLabel} aria-label={copyLabel} onClick={copy}>{copyIcon}</button>}
      {expanded ? <Dialog.Close aria-label="关闭全屏" title="关闭全屏"><X /></Dialog.Close> :
        <Dialog.Trigger aria-label={"展开" + label} title={"展开" + label}><Maximize2 /></Dialog.Trigger>}
    </div>
  )
  return (
    <Dialog.Root open={expanded} onOpenChange={setExpanded}>
      <div className={"md-block md-" + kind}>
        {!expanded && actions}
        {content}
      </div>
      <Dialog.Portal>
        <Dialog.Overlay className="fixed inset-0 z-[65] bg-black/50" />
        <Dialog.Content aria-describedby={undefined} className="md-full prose-chat fixed inset-3 z-[66] flex min-w-0 flex-col rounded-dialog border bg-background p-4 shadow-float sm:inset-8">
          <div className="mb-3 flex items-center justify-between">
            <Dialog.Title className="text-sm font-medium">{label}</Dialog.Title>
            {expanded && actions}
          </div>
          <div ref={fullBody} onWheelCapture={wheel} className={"md-block md-" + kind}>{children}</div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  )
}

const components: StreamdownProps["components"] = {
  table: ({ children, node }) => (
    <MarkdownTable node={node}><RichBlock kind="table"><table>{children}</table></RichBlock></MarkdownTable>
  ),
  pre: ({ children, node }) => {
    const code = node?.children[0]
    if (code?.type !== "element" || code.tagName !== "code") return <pre>{children}</pre>
    const source = code.children.map((part) => part.type === "text" ? part.value : "").join("").replace(/\n$/, "")
    const languages = String(code.properties.className).split(/[, ]+/)
    if (languages.some(lang => lang.toLowerCase() === "language-chart")) {
      try {
        const spec: unknown = JSON.parse(source)
        return <ChartRenderer raw={spec} />
      } catch { /* 编辑未完成时按普通代码显示。 */ }
    }
    const diagram = languages.includes("language-mermaid")
    return <RichBlock kind={diagram ? "diagram" : "code"} source={source}>{children}</RichBlock>
  },
}

export function Markdown({ children, streaming = false }: { children: string; streaming?: boolean }) {
  return (
    <div className="prose-chat">
      <Streamdown className="md-body space-y-0" components={components} controls={false} mermaid={mermaid}
        rehypePlugins={rehypePlugins} remarkPlugins={remarkPlugins} mode={streaming ? "streaming" : "static"} isAnimating={streaming}
        parseIncompleteMarkdown={streaming}>{children}</Streamdown>
    </div>
  )
}

// 普通文本保留原始换行；表格允许省略行首和行尾的竖线。
export function hasMarkdown(text: string) {
  return /(^|\n) {0,3}(?:#{1,6}\s|[-+*]\s|>|\d+[.)]\s|~~~|[-=_*]{3,}\s*$)|\|.*\n\s*\|?\s*:?-+|[`]|\*\*|__|~~|\]\(|\$[^$\n]+\$|([*_])[^\n]+?\2/m.test(text)
}
