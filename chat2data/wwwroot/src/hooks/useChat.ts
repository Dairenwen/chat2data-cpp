// 聊天状态：由自有 SSE 协议驱动，不使用 Vercel AI SDK 的 useChat。
import { useCallback, useEffect, useRef, useState } from "react"
import { collectCharts, type AnalysisRound } from "../lib/analysis"
import type { AnalysisResult, ToolActivity } from "../api/ai"
import type { ApiError } from "../api/client"
import { type StreamParams, sendStreamMessage } from "../api/stream"

export type ChatMessage = {
  id: string
  timestamp?: number
  role: "user" | "assistant"
  content: string
  // 仅助手消息：所用模型名称。
  modelName?: string
  analysisResult?: AnalysisResult
  toolActivities?: ToolActivity[]
  // 流式失败或被中断，回答未完成。
  incomplete?: boolean
  error?: ApiError
}

type Context = Omit<StreamParams, "message">

let counter = 0
const nextId = () => `m${Date.now()}-${counter++}`

export function useChat(collectAnalysis: boolean) {
  const [rounds, setRounds] = useState<AnalysisRound[]>([])
  const [messages, setMessages] = useState<ChatMessage[]>([])
  const [chartEvent, setChartEvent] = useState(0)
  const [streaming, setStreaming] = useState(false)
  const abortRef = useRef<(() => void) | null>(null)
  const lastRef = useRef<{ text: string; context: Context; modelName?: string } | null>(null)
  useEffect(() => () => { abortRef.current?.() }, [])

  const patchLast = useCallback((patch: (message: ChatMessage) => ChatMessage) => {
    setMessages((list) => list.map((message, i) => (i === list.length - 1 ? patch(message) : message)))
  }, [])

  const run = useCallback((text: string, context: Context, modelName?: string) => {
    lastRef.current = { text, context, modelName }
    setStreaming(true)
    const id = nextId()
    const backend: unknown[] = []
    let content = ""
    let opened = false
    function publish(answer: string) {
      if (!collectAnalysis) return
      const cards = collectCharts(answer, backend)
      if (!cards.length) return
      setRounds(previous => [{ id, question: text, cards }, ...previous.filter(item => item.id !== id)])
      if (!opened) setChartEvent(n => n + 1)
      opened = true
    }
    abortRef.current = sendStreamMessage({ ...context, message: text }, {
      onAnalysis: (analysisResult) => {
        if (Array.isArray(analysisResult.charts) && analysisResult.charts.length) {
          backend.push(...analysisResult.charts)
          publish("")
        }
      },
      onDelta: (delta) => {
        content += delta
        patchLast(message => ({ ...message, content: message.content + delta }))
      },
      onToolActivity: (activity) => patchLast((message) => {
        // 同一工具 ID 的结束帧更新现有卡片，保留调用顺序。
        const tools = message.toolActivities ?? []
        const toolActivities = tools.some((tool) => tool.id === activity.id)
          ? tools.map((tool) => tool.id === activity.id ? activity : tool)
          : [...tools, activity]
        return { ...message, toolActivities }
      }),
      onDone: () => {
        publish(content)
        abortRef.current = null
        setStreaming(false)
      },
      onError: (error) => {
        abortRef.current = null
        setStreaming(false)
        patchLast((message) => ({ ...message, incomplete: true, error }))
      },
    })
  }, [patchLast, collectAnalysis])

  const send = useCallback((text: string, context: Context, modelName?: string) => {
    if (abortRef.current) return
    setMessages((list) => [
      ...list,
      { id: nextId(), role: "user", content: text, timestamp: Date.now() },
      { id: nextId(), role: "assistant", content: "", modelName },
    ])
    run(text, context, modelName)
  }, [run])

  // 手动重试：丢弃未完成的助手消息，重新提交同一问题。
  const retry = useCallback((modelConfigId: string, modelName?: string) => {
    const last = lastRef.current
    if (!last || streaming) return
    setMessages((list) => [...list.slice(0, -1), { id: nextId(), role: "assistant", content: "", modelName }])
    run(last.text, { ...last.context, modelConfigId }, modelName)
  }, [run, streaming])

  // 仅停止接收；后端不一定随之停止生成。
  const stop = useCallback(() => {
    if (!abortRef.current) return
    abortRef.current?.()
    abortRef.current = null
    setStreaming(false)
    patchLast((message) => ({ ...message, incomplete: true }))
  }, [patchLast])

  const reset = useCallback((next: ChatMessage[] = []) => {
    abortRef.current?.()
    abortRef.current = null
    lastRef.current = null
    setStreaming(false)
    setMessages(next)
    const restored: AnalysisRound[] = []
    if (collectAnalysis) next.forEach((message, i) => {
      if (message.role !== "assistant" || message.incomplete) return
      const cards = collectCharts(message.content, message.analysisResult?.charts)
      if (cards.length) restored.push({ id: message.id || String(i), question: next[i - 1]?.content ?? "", cards })
    })
    setRounds(restored.reverse())
  }, [collectAnalysis])

  return { messages, rounds, chartEvent, streaming, send, retry, stop, reset }
}
