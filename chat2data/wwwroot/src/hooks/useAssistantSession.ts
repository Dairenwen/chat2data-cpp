// 三种对话共用的会话流程：选择模型、创建会话、恢复历史和发送消息。
import { aiEnabled } from "../lib/constants"
import { useQueryClient } from "@tanstack/react-query"
import { useCallback, useEffect, useRef, useState } from "react"
import { ai, type ChatHistory, type SessionType } from "../api/ai"
import { errorMessage } from "../api/client"
import type { StreamParams } from "../api/stream"
import { navigate, useHashRoute } from "../lib/router"
import { toast } from "../store/toast"
import { type ChatMessage, useChat } from "./useChat"
import { useModels } from "./useModels"

type Options = {
  type: SessionType
  onReset?: () => void
  onHistory?: (history: ChatHistory) => void
}

export function useAssistantSession(options: Options) {
  const { query } = useHashRoute()
  const newKey = query.get("new")
  const openId = query.get("open")
  const queryClient = useQueryClient()
  const models = useModels()
  const chat = useChat(options.type !== "plain")
  const [sessionId, setSessionId] = useState("")
  const [creating, setCreating] = useState(false)
  const [history, setHistory] = useState<{ loading: boolean; error: unknown }>({ loading: false, error: null })
  const [historyTry, setHistoryTry] = useState(0)
  const callbacks = useRef(options)
  callbacks.current = options
  const generation = useRef(0)

  const resetSession = useCallback(() => {
    generation.current++
    chat.reset()
    setSessionId("")
    setCreating(false)
    setHistory({ loading: false, error: null })
  }, [chat.reset])

  useEffect(() => {
    resetSession()
    const current = generation.current
    setHistory({ loading: aiEnabled && !!openId, error: null })
    callbacks.current.onReset?.()
    if (aiEnabled && openId) {
      ai.history(openId).then((data) => {
        if (current !== generation.current) return
        const messages: ChatMessage[] = data.messageList
          .filter((item) => ["user", "assistant"].includes(item.role.toLowerCase()))
          .map((item) => ({
            id: item.id,
            timestamp: item.timestamp,
            role: item.role.toLowerCase() as ChatMessage["role"],
            content: item.content,
            modelName: item.modelName,
            toolActivities: item.toolActivities,
            analysisResult: item.analysisResult,
          }))
        chat.reset(messages)
        if (data.modelConfigId) models.setModelId(data.modelConfigId)
        setSessionId(openId)
        callbacks.current.onHistory?.(data)
        setHistory({ loading: false, error: null })
      }).catch((error) => {
        if (current === generation.current) setHistory({ loading: false, error })
      })
    }
    // 页面跳转使旧请求失效，历史加载和新建会话共用这一代次。
    return () => { generation.current++ }
  }, [newKey, openId, historyTry, chat.reset, resetSession])

  const createSession = useCallback(async () => {
    if (!aiEnabled || !models.modelId || creating) return
    const current = generation.current
    setCreating(true)
    try {
      const created = await ai.createSession(models.modelId, options.type)
      if (current !== generation.current) return
      chat.reset()
      setSessionId(created.chatSessionId)
      void queryClient.invalidateQueries({ queryKey: ["chatSessions"] })
      // Excel 先完成文件关联，再由工作台打开会话。
      if (newKey) {
        // 替换一次性新建地址，浏览器后退时不会再次创建空会话。
        location.replace(`#/${options.type}?open=${encodeURIComponent(created.chatSessionId)}`)
      } else if (options.type !== "excel") navigate(options.type, { open: created.chatSessionId })
      return created.chatSessionId
    } catch (error) {
      if (current === generation.current) toast.error(errorMessage(error))
    } finally {
      if (current === generation.current) setCreating(false)
    }
  }, [models.modelId, creating, options.type, queryClient, chat.reset, newKey])

  // 侧栏的新建请求在模型加载完成后执行一次，避免重复渲染创建多个会话。
  const handledNew = useRef<string | null>(null)
  useEffect(() => {
    if (!newKey || openId || !models.modelId || creating || handledNew.current === newKey) return
    const timer = window.setTimeout(() => {
      handledNew.current = newKey
      void createSession()
    }, 0)
    return () => window.clearTimeout(timer)
  }, [newKey, openId, models.modelId, creating, createSession, options.type])

  function send(text: string, context: Omit<StreamParams, "message" | "chatSessionId"> = {}) {
    if (!sessionId || chat.streaming) return
    chat.send(text, { ...context, chatSessionId: sessionId, modelConfigId: models.modelId }, models.selected?.modelName)
  }

  // 服务端先保存消息再发送结束帧，回复结束后更新标题和消息条数。
  const wasStreaming = useRef(false)
  useEffect(() => {
    if (wasStreaming.current && !chat.streaming) void queryClient.invalidateQueries({ queryKey: ["chatSessions"] })
    wasStreaming.current = chat.streaming
  }, [chat.streaming, queryClient])

  return {
    chat, models, sessionId, creating, createSession, resetSession, send, history,
    retryHistory: () => setHistoryTry((value) => value + 1),
  }
}

export type AssistantSession = ReturnType<typeof useAssistantSession>
