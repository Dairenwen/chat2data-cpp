// 智能 Excel 助手：聊天 + 文件预览 + 结果分析。
// 上传和预览可单独使用，创建会话时关联当前文件。
import { useQuery } from "@tanstack/react-query"
import { useEffect, useRef, useState } from "react"
import { sessionTypes } from "../api/ai"
import { errorMessage } from "../api/client"
import { files } from "../api/files"
import type { ExcelPreview } from "../api/files"
import { AnalysisPanel } from "../components/AnalysisPanel"
import { AssistantChat } from "../components/AssistantChat"
import { useAssistantSession } from "../hooks/useAssistantSession"
import { AssistantWorkbench } from "../components/AssistantWorkbench"
import { SheetPreview } from "../components/SheetPreview"
import { UploadPanel } from "../components/UploadPanel"
import { Button, EmptyState, ErrorState, ListSkeleton } from "../components/ui"
import { type UploadResult, useUpload } from "../hooks/useUpload"
import { excelExt } from "../lib/constants"
import { navigate, useHashRoute } from "../lib/router"
import { formatSize } from "../lib/utils"
import { toast } from "../store/toast"

// 从“我的文件”中选择已有 Excel，关联到当前聊天会话。
function FilePicker({ onPick, onCancel }: { onPick: (fileId: string) => void; onCancel: () => void }) {
  const query = useQuery({ queryKey: ["files"], queryFn: files.list })
  const excel = (query.data ?? []).filter((item) => item.fileName.toLowerCase().endsWith(`.${excelExt}`))
  return (
    <div className="grid gap-3 p-4">
      <div className="flex items-center justify-between">
        <p className="text-base">从我的文件中选择</p>
        <Button variant="ghost" size="sm" onClick={onCancel}>取消</Button>
      </div>
      {query.isPending ? <ListSkeleton rows={4} /> : query.isError ? (
        <ErrorState error={query.error} onRetry={() => void query.refetch()} />
      ) : !excel.length ? (
        <EmptyState title="还没有 Excel 文件" hint="请先上传一个 .xlsx 文件。" />
      ) : (
        <ul className="grid gap-1">
          {excel.map((item) => (
            <li key={item.fileId}>
              <button
                onClick={() => onPick(item.fileId)}
                className="flex w-full items-center justify-between gap-3 rounded-md border px-3 py-2 text-left text-sm transition-ui hover:bg-accent"
              >
                <span className="min-w-0 truncate" title={item.fileName}>{item.fileName}</span>
                <span className="shrink-0 text-xs text-muted-foreground">{formatSize(item.fileSize)}</span>
              </button>
            </li>
          ))}
        </ul>
      )}
    </div>
  )
}

export function ExcelPage() {
  const { query } = useHashRoute()
  const fileParam = query.get("file")
  const picker = useRef<HTMLInputElement>(null)

  const [fileId, setFileId] = useState("")
  const [preview, setPreview] = useState<ExcelPreview>()
  const [tab, setTab] = useState<"data" | "analysis">("data")
  const [picking, setPicking] = useState(false)
  const upload = useUpload(async ({ fileId: id, preview: data }: UploadResult, _file, signal) => {
    const chatId = await bindFile(id, signal)
    if (signal.aborted) return
    setFileId(id)
    setPreview(data)
    setTab("data")
    navigate("excel", chatId ? { open: chatId } : { file: id })
  })
  const assistant = useAssistantSession({
    type: sessionTypes.excel,
    onReset: () => {
      upload.reset()
      setFileId("")
      setPreview(undefined)
      setPicking(false)
      setTab("data")
    },
    onHistory: (data) => {
      setFileId(data.fileId ?? "")
      setPreview(undefined)
    },
  })
  const { sessionId: chatSessionId } = assistant

  // 从我的文件打开：展示该文件数据。
  useEffect(() => {
    if (!fileParam) return
    setFileId(fileParam)
    setPreview(undefined)
  }, [fileParam])

  function switchFile() {
    if (assistant.chat.streaming || !window.confirm("切换后将在新会话中选择文件，当前工作副本不会带入新会话。确定切换吗？")) return
    navigate("excel", { new: String(Date.now()) })
  }

  // 每个会话仅允许首次关联或同一文件重试。
  async function bindFile(id: string, signal?: AbortSignal) {
    if (!chatSessionId || assistant.chat.messages.length) return
    await files.mapChat(id, chatSessionId, signal)
    return chatSessionId
  }

  async function createSession() {
    const id = await assistant.createSession()
    if (!id) return
    try {
      if (fileId) await files.mapChat(fileId, id)
      navigate("excel", { open: id })
    } catch (failure) {
      toast.error(errorMessage(failure))
    }
  }

  async function pickExisting(id: string) {
    try {
      const chatId = await bindFile(id)
      setFileId(id)
      setPreview(undefined)
      setPicking(false)
      navigate("excel", chatId ? { open: chatId } : { file: id })
    } catch (failure) {
      toast.error(errorMessage(failure))
    }
  }

  const overview = useQuery({
    queryKey: ["preview", fileId, "overview"],
    queryFn: () => files.preview(fileId),
    enabled: !!fileId,
    initialData: preview?.fileId === fileId ? preview : undefined,
  })
  const info = overview.data

  const showUpload = !fileId || upload.active || upload.stage === "error"
  const data = (query.has("new") || (query.has("open") && !chatSessionId)) ? (
    <div className="p-4 text-sm">{assistant.history.error ? "会话加载失败" : "正在打开会话…"}</div>
  ) : picking ? (
    <FilePicker onPick={(id) => void pickExisting(id)} onCancel={() => setPicking(false)} />
  ) : showUpload ? (
    <div className="flex min-h-full flex-col">
      <UploadPanel
        stage={upload.stage}
        percent={upload.percent}
        active={upload.active}
        error={upload.error}
        accept=".xlsx"
        hint="仅支持 .xlsx，不超过 10 MB"
        onFile={(file) => void upload.start(file)}
        onCancel={upload.cancel}
        onRetry={upload.retry}
        onPickExisting={() => setPicking(true)}
      />
    </div>
  ) : (
    <div className="flex h-full min-h-0 flex-col">
      <div className="flex shrink-0 items-center gap-3 border-b px-3 py-2 text-sm">
        <span className="min-w-0 flex-1 truncate" title={info?.fileName}>{info?.fileName ?? "当前文件"}</span>
        {info && (
          <span className="shrink-0 text-xs text-muted-foreground">
            {formatSize(info.fileSize)} · {info.excelData.sheets.length} 个工作表
          </span>
        )}
        <Button variant="outline" size="sm" disabled={assistant.chat.streaming} onClick={() => switchFile()}>更换文件</Button>
      </div>
      <div className="min-h-0 flex-1"><SheetPreview key={fileId} fileId={fileId} initial={info} /></div>
    </div>
  )

  const chatArea = (compact: boolean) => (
    <>
      <AssistantChat
        compact={compact}
        assistant={assistant}
        kind="excel"
        busy={upload.active || picking || assistant.creating}
        onCreate={() => void createSession()}
        onSend={(text) => fileId ? assistant.send(text, { fileId }) : toast.info("请先上传或选择 Excel 文件。")}
        onAttach={() => fileId ? switchFile() : picker.current?.click()}
      />
      <input
        ref={picker}
        type="file"
        accept=".xlsx"
        hidden
        onChange={(event) => {
          const file = event.target.files?.[0]
          event.target.value = ""
          if (!file) return
          setTab("data")
          void upload.start(file)
        }}
      />
    </>
  )

  return (
    <AssistantWorkbench
      selectSource={!!chatSessionId && !fileId && !assistant.history.loading}
      title="智能 Excel 助手"
      chat={chatArea}
      data={data}
      chartEvent={assistant.chat.chartEvent} analysis={<AnalysisPanel rounds={assistant.chat.rounds} />}
      tab={tab}
      onTabChange={setTab}
    />
  )
}
