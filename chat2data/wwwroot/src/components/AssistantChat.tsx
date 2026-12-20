import { aiEnabled } from "../lib/constants"
import { ChevronDown, ChevronUp, Database, FileSpreadsheet, MessageSquare } from "lucide-react"
import { useId, useState } from "react"
import { cn } from "../lib/utils"
import type { AssistantSession } from "../hooks/useAssistantSession"
import { Composer } from "./Composer"
import { MessageList } from "./MessageList"
import { ModelSelect } from "./ModelSelect"
import { Button, ErrorState, ListSkeleton } from "./ui"

type Props = {
  assistant: AssistantSession
  kind: "excel" | "db" | "plain"
  busy?: boolean
  compact?: boolean
  onCreate: () => void
  onSend: (text: string) => void
  onResendBlocked?: () => void
  onAttach?: () => void
}

// 三种对话共用消息、模型选择和输入区，上传入口由 Excel 页提供。
export function AssistantChat({ assistant, kind, busy, compact = false, onCreate, onSend, onAttach, onResendBlocked }: Props) {
  const { chat, models, sessionId, creating, history, retryHistory } = assistant
  const Icon = kind === "excel" ? FileSpreadsheet : kind === "db" ? Database : MessageSquare
  const [transcriptOpen, setTranscriptOpen] = useState(false)
  const transcriptId = useId()
  if (!aiEnabled) return (
    <p role="status" className={cn("text-sm text-muted-foreground", compact ? "mx-auto rounded-full border bg-card px-4 py-2 text-center" : "p-6")}>
      {compact ? "AI 分析待开放" : "AI 分析待开放，请在数据区上传文件或查看数据表。"}
    </p>
  )
  const showTranscript = !compact || transcriptOpen
  return (
    <div className="flex min-h-0 flex-1 flex-col">
      <div
        id={transcriptId}
        hidden={!showTranscript}
        className={cn(showTranscript && "flex min-h-0 flex-1 flex-col", compact && "mx-4 mb-2 h-[min(42vh,28rem)] flex-none overflow-hidden rounded-2xl border bg-background shadow-float")}
      >
        {history.loading ? (
          <div className="p-6"><ListSkeleton rows={4} /></div>
        ) : history.error ? (
          <ErrorState error={history.error} onRetry={retryHistory} />
        ) : !chat.messages.length ? (
          <div className="grid flex-1 content-center justify-items-center gap-5 px-6 pb-10 text-center">
            <span className="grid size-14 place-items-center rounded-2xl bg-verdant/10 text-verdant"><Icon className="size-7" strokeWidth={1.4} /></span>
            <h2 className="text-2xl tracking-tight">{kind === "excel" ? "开始分析 Excel" : kind === "db" ? "开始查询数据库" : "开始对话"}</h2>
            {!sessionId && (
              <Button disabled={creating || !models.modelId || history.loading} onClick={onCreate}>
                {creating ? "创建中…" : "新建会话"}
              </Button>
            )}
          </div>
        ) : <MessageList key={sessionId} sessionId={sessionId} onResend={onSend} onResendBlocked={onResendBlocked} canConfirm={kind !== "plain"} busy={busy} messages={chat.messages} streaming={chat.streaming} onRetry={() => chat.retry(models.modelId, models.selected?.modelName)} />}
      </div>
      {compact && (
        <Button
          variant="outline" size="sm" className="absolute left-1/2 -top-8 -translate-x-1/2 gap-1.5 whitespace-nowrap leading-none [&_svg]:block"
          aria-controls={transcriptId} aria-expanded={transcriptOpen}
          onClick={() => setTranscriptOpen((open) => !open)}
        >
          {transcriptOpen ? <ChevronDown /> : <ChevronUp />}
          {transcriptOpen ? "收起对话" : "展开对话"}
        </Button>
      )}
      <Composer
        key={sessionId}
        streaming={chat.streaming}
        busy={busy || history.loading}
        disabled={!sessionId || history.loading}
        placeholder={!sessionId ? "请先新建会话" : kind === "plain" ? "输入你的问题" : "你想了解数据中的什么？"}
        onSend={onSend}
        onStop={chat.stop}
        onAttach={onAttach}
        attachDisabledReason={!sessionId ? "请先新建会话" : undefined}
        footer={<ModelSelect
          models={models.models} loading={models.loading} error={models.error}
          value={models.modelId} onChange={models.setModelId}
          disabled={creating || history.loading || chat.streaming}
        />}
      />
    </div>
  )
}
