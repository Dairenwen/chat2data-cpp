import { Compartment, EditorState, type Range } from "@codemirror/state"
import { Decoration, EditorView, keymap, placeholder, WidgetType } from "@codemirror/view"
import { defaultKeymap, history, historyKeymap } from "@codemirror/commands"
import { useLayoutEffect, useRef } from "react"
import { createRoot, type Root } from "react-dom/client"
import type { Nodes } from "mdast"
import { unified } from "unified"
import remarkParse from "remark-parse"
import remarkGfm from "remark-gfm"
import remarkMath from "remark-math"
import { Markdown } from "./Markdown"

const parser = unified().use(remarkParse).use(remarkGfm).use(remarkMath)

class ListMarker extends WidgetType {
  constructor(readonly label: string) { super() }
  eq(other: ListMarker) { return this.label === other.label }
  toDOM() {
    const marker = document.createElement("span")
    marker.className = "draft-marker"
    marker.textContent = this.label
    return marker
  }
}

// 图表直接占用对应源码的文档位置，复制、撤销及发送始终使用原始 Markdown。
class RenderedBlock extends WidgetType {
  private root?: Root
  constructor(readonly source: string, readonly inline = false) { super() }
  eq(other: RenderedBlock) { return this.source === other.source && this.inline === other.inline }
  toDOM() {
    const host = document.createElement("div")
    host.className = this.inline ? "draft-formula" : "draft-block"
    this.root = createRoot(host)
    this.root.render(<Markdown>{this.source}</Markdown>)
    return host
  }
  destroy() {
    const root = this.root
    queueMicrotask(() => root?.unmount())
  }
}

// 从电子表格复制的矩形选区在剪贴板中以制表符分隔。只转换有表头的规则区域。
function pastedTable(text: string) {
  if (!text.includes("\t") || !text.includes("\n")) return
  const grid = text.replace(/\r\n?/g, "\n").replace(/\n$/, "").split("\n").map(line => line.split("\t"))
  const [header] = grid
  if (grid.length < 2 || header.length < 2 || header.some(s => !s.trim()) ||
      grid.some(row => row.length !== header.length || row.some(s => s.startsWith('"')))) return
  const row = (cells: string[]) => "| " + cells.map(s => s.trim().replaceAll("|", "\\|")).join(" | ") + " |"
  return [row(header), row(header.map(() => "---")), ...grid.slice(1).map(row)].join("\n")
}

const rendered = EditorView.decorations.compute(["doc"], state => {
  const source = state.doc.toString()
  const ranges: Range<Decoration>[] = []
  function hide(from: number, to: number) {
    if (to > from) ranges.push(Decoration.replace({}).range(from, to))
  }
  function visit(node: Nodes) {
    const start = node.position?.start.offset
    const end = node.position?.end.offset
    if (start == null || end == null || start >= end) return
    const raw = source.slice(start, end)
    // 行内替换保留表格末尾的光标，块级替换会吞掉正在输入的下一格。
    if (node.type === "table" ||
        (node.type === "code" && node.lang?.toLowerCase() === "chart" && /\n(?:`{3,}|~{3,})\s*$/.test(raw)) ||
        (node.type === "math" && raw.endsWith("$$"))) {
      ranges.push(Decoration.replace({ widget: new RenderedBlock(raw) }).range(start, end))
      return
    }
    if (node.type === "inlineMath") {
      ranges.push(Decoration.replace({ widget: new RenderedBlock(raw, true) }).range(start, end))
      return
    }
    const mark = (className: string) => ranges.push(Decoration.mark({ class: className }).range(start, end))
    if (node.type === "listItem" && /^[-+*](?:\s|$)/.test(raw)) {
      const task = /^[-+*]\s+\[[ xX]\]/.exec(raw)
      const marker = task ? (node.checked ? "☑" : "☐") : "•"
      ranges.push(Decoration.replace({ widget: new ListMarker(marker) }).range(start, start + (task?.[0].length ?? 1)))
    } else if (node.type === "heading") {
      mark("draft-h" + node.depth)
      hide(start, start + (/^#{1,6}\s+/.exec(raw)?.[0].length ?? 0))
    } else if (node.type === "strong" || node.type === "emphasis" || node.type === "delete" || node.type === "inlineCode") {
      const width = node.type === "inlineCode" ? (/^`+/.exec(raw)?.[0].length ?? 1)
        : node.type === "emphasis" ? 1 : node.type === "delete" && !raw.startsWith("~~") ? 1 : 2
      mark("draft-" + node.type)
      hide(start, start + width)
      hide(end - width, end)
    } else if (node.type === "link") {
      mark("draft-link")
      if (raw.startsWith("[")) {
        hide(start, start + 1)
        hide(node.children.at(-1)?.position?.end.offset ?? end, end)
      }
    } else if (node.type === "blockquote") mark("draft-quote")
    else if (node.type === "code") mark("draft-inlineCode")
    if ("children" in node) node.children.forEach(visit)
  }
  visit(parser.parse(source))
  return Decoration.set(ranges, true)
})

const config = new Compartment()
function settings(label: string, disabled: boolean, plain: boolean) {
  return [
    placeholder(label), EditorView.editable.of(!disabled), EditorState.readOnly.of(disabled),
    EditorView.contentAttributes.of({ "aria-label": "输入消息", "aria-disabled": String(disabled), "aria-multiline": "true" }),
    plain ? [] : rendered,
  ]
}

type Props = {
  label: string
  disabled: boolean
  plain: boolean
  refocus: boolean
  onChange: (value: string) => void
  onSubmit: () => void
}

export function MarkdownInput(props: Props) {
  const host = useRef<HTMLDivElement>(null)
  const view = useRef<EditorView | null>(null)
  const latest = useRef(props)
  latest.current = props
  useLayoutEffect(() => {
    const { label, disabled, plain } = latest.current
    const editor = new EditorView({
      parent: host.current!,
      extensions: [
        config.of(settings(label, disabled, plain)), history(), EditorView.lineWrapping,
        EditorView.domEventHandlers({
          paste(event, editor) {
            if (latest.current.plain || editor.state.readOnly || editor.state.doc.length) return false
            const markdown = pastedTable(event.clipboardData?.getData("text/plain") ?? "")
            if (!markdown) return false
            editor.dispatch(editor.state.replaceSelection(markdown), { userEvent: "input.paste", scrollIntoView: true })
            return true
          },
          keydown(event, editor) {
            if (event.key !== "Enter" || event.isComposing || event.keyCode === 229 || editor.composing) return false
            if (event.shiftKey) {
              editor.dispatch(editor.state.replaceSelection("\n"), { scrollIntoView: true })
            } else latest.current.onSubmit()
            return true
          },
        }),
        keymap.of([...defaultKeymap, ...historyKeymap]),
        EditorView.updateListener.of(update => {
          if (update.docChanged) latest.current.onChange(update.state.doc.toString())
        }),
      ],
    })
    view.current = editor
    if (latest.current.refocus && !disabled) editor.focus()
    return () => { editor.destroy(); view.current = null }
  }, [])
  useLayoutEffect(() => {
    view.current?.dispatch({ effects: config.reconfigure(settings(props.label, props.disabled, props.plain)) })
  }, [props.label, props.disabled, props.plain])
  return <div ref={host} className="draft-editor chat-text" />
}
