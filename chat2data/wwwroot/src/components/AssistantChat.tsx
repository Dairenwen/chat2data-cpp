import { aiEnabled } from "../lib/constants"
import { Database, FileSpreadsheet } from "lucide-react"
import type { AssistantSession } from "../hooks/useAssistantSession"
import { Composer } from "./Composer"
import { MessageList } from "./MessageList"
import { ModelSelect } from "./ModelSelect"
import { Button, ErrorState, ListSkeleton } from "./ui"

type Props = {
  assistant: AssistantSession
  kind: "excel" | "db"
  busy?: boolean
  onCreate: () => void
  onSend: (text: string) => void
  onAttach?: () => void
}

// 两个工作台共用消息、模型选择和输入区，上传入口由 Excel 页提供。
export function AssistantChat({ assistant, kind, busy, onCreate, onSend, onAttach }: Props) {
  const { chat, models, sessionId, modelName, creating, history, retryHistory } = assistant
  const Icon = kind === "excel" ? FileSpreadsheet : Database
  if (!aiEnabled) return <p role="status" className="p-6 text-sm text-muted-foreground">AI 分析待开放，请在数据区上传文件或查看数据表。</p>
  return (
    <div className="flex min-h-0 flex-1 flex-col">
      {history.loading ? (
        <div className="p-6"><ListSkeleton rows={4} /></div>
      ) : history.error ? (
        <ErrorState error={history.error} onRetry={retryHistory} />
      ) : !chat.messages.length ? (
        <div className="grid flex-1 content-center justify-items-center gap-5 px-6 pb-10 text-center">
          <span className="grid size-14 place-items-center rounded-2xl bg-verdant/10 text-verdant"><Icon className="size-7" strokeWidth={1.4} /></span>
          <h2 className="text-2xl tracking-tight">{kind === "excel" ? "开始分析 Excel" : "开始查询数据库"}</h2>
          {!sessionId && (
            <Button disabled={creating || !models.modelId || history.loading} onClick={onCreate}>
              {creating ? "创建中…" : "新建会话"}
            </Button>
          )}
        </div>
      ) : <MessageList messages={chat.messages} streaming={chat.streaming} onRetry={chat.retry} />}
      <Composer
        key={sessionId}
        streaming={chat.streaming}
        busy={busy || history.loading}
        disabled={!sessionId || history.loading}
        placeholder={sessionId ? "你想了解数据中的什么？" : "请先新建会话"}
        onSend={onSend}
        onStop={chat.stop}
        onAttach={onAttach}
        attachDisabledReason={!sessionId ? "请先新建会话" : undefined}
        footer={<ModelSelect
          models={models.models} loading={models.loading} error={models.error}
          value={models.modelId} onChange={models.setModelId}
          lockedName={sessionId ? modelName || "已锁定" : undefined}
        />}
      />
    </div>
  )
}
