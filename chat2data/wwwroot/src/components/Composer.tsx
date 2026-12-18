// 输入框：Enter 发送，Shift+Enter 换行；输入法组合输入期间 Enter 不发送。
import { ArrowUp, Eye, Pencil, Paperclip, Square } from "lucide-react"
import { type ReactNode, useState } from "react"
import { MarkdownInput } from "./MarkdownInput"
import { Button } from "./ui"

type Props = {
  streaming: boolean
  // 上传或解析期间禁用发送。
  busy?: boolean
  disabled?: boolean
  placeholder?: string
  onSend: (text: string) => void
  onStop: () => void
  // 附件按钮：未提供时不显示；attachDisabledReason 非空时禁用并以 tooltip 说明。
  onAttach?: () => void
  attachDisabledReason?: string
  // 输入框下方的附加控件（模型选择器等）。
  footer?: ReactNode
}

export function Composer({ streaming, busy, disabled, placeholder, onSend, onStop, onAttach, attachDisabledReason, footer }: Props) {
  const [text, setText] = useState("")
  const [plain, setPlain] = useState(false)
  const [revision, setRevision] = useState(0)
  const canSend = !!text.trim() && !busy && !disabled && !streaming

  function submit() {
    if (!canSend) return
    onSend(text.trim())
    setText("")
    setPlain(false)
    setRevision(n => n + 1)
  }

  return (
    <div className="mx-auto w-full max-w-3xl px-4 pb-5">
      <div className="composer px-3 py-2.5 transition-ui">
        <MarkdownInput key={revision} refocus={revision > 0} plain={plain} onChange={setText} onSubmit={submit}
          label={placeholder ?? "输入问题，Enter 发送，Shift+Enter 换行"} disabled={!!disabled} />
        <div className="flex min-h-9 items-center gap-2">
          {onAttach && (
            <span title={attachDisabledReason}>
              <Button variant="ghost" size="icon" aria-label="上传 Excel 文件" title="上传 Excel 文件（.xlsx）" className="rounded-full hover:bg-accent" disabled={!!attachDisabledReason || busy} onClick={onAttach}>
                <Paperclip />
              </Button>
            </span>
          )}
          <div className="min-w-0 flex-1">{footer}</div>
          {text.trim() && <Button variant="ghost" size="icon" className="rounded-full" aria-pressed={plain}
            aria-label={plain ? "实时渲染" : "编辑 Markdown 源码"} title={plain ? "实时渲染" : "编辑 Markdown 源码"}
            onMouseDown={event => event.preventDefault()} onClick={() => setPlain(!plain)}>
            {plain ? <Eye /> : <Pencil />}
          </Button>}
          {streaming ? (
            <Button variant="outline" size="icon" className="rounded-full" aria-label="停止生成" title="停止生成" onClick={onStop}><Square /></Button>
          ) : (
            <Button size="icon" className="rounded-full" aria-label="发送消息" disabled={!canSend} onClick={submit}><ArrowUp /></Button>
          )}
        </div>
      </div>
    </div>
  )
}
