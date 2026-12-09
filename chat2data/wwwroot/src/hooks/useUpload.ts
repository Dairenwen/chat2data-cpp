// Excel 两步上传：同一文件失败重试时沿用已登记的 fileId。
import { useCallback, useEffect, useRef, useState } from "react"
import { ApiError } from "../api/client"
import { type ExcelPreview, fileError, files } from "../api/files"
import { excelExt, uploadMaxBytes } from "../lib/constants"
import { queryClient } from "../lib/query"

export type UploadStage = "idle" | "validating" | "info" | "uploading" | "parsing" | "ready" | "error"
export const stageText: Record<UploadStage, string> = {
  idle: "", validating: "校验文件", info: "上传文件信息", uploading: "上传文件",
  parsing: "服务端解析", ready: "预览就绪", error: "上传失败",
}
export type UploadResult = { fileId: string; preview: ExcelPreview }

// 文件格式和大小与服务端约定保持一致。
export function validateExcel(file: File) {
  const ext = file.name.includes(".") ? file.name.split(".").pop()!.toLowerCase() : ""
  if (ext !== excelExt) return "仅支持 .xlsx 格式的 Excel 文件。"
  if (file.size > uploadMaxBytes) return "文件超过 10 MB，请压缩或拆分后再上传。"
  if (file.size === 0) return "文件为空。"
  return ""
}

type UploadAttempt = { file: File; fileId: string; uploaded: boolean }

export function useUpload(onReady: (result: UploadResult, file: File, signal: AbortSignal) => void | Promise<void>) {
  const [stage, setStage] = useState<UploadStage>("idle")
  const [percent, setPercent] = useState(0)
  const [error, setError] = useState<unknown>(null)
  const controller = useRef<AbortController | null>(null)
  const attempt = useRef<UploadAttempt | null>(null)
  const ready = useRef(onReady)
  ready.current = onReady
  useEffect(() => () => { controller.current?.abort() }, [])

  const run = useCallback(async (current: UploadAttempt) => {
    if (controller.current) return
    const abort = new AbortController()
    controller.current = abort
    setError(null)
    setPercent(0)
    setStage("validating")
    try {
      const problem = validateExcel(current.file)
      if (problem) throw new ApiError(problem, "business")
      if (!current.fileId) {
        setStage("info")
        current.fileId = await files.uploadInfo(current.file.name, current.file.size, excelExt, abort.signal)
      }
      if (abort.signal.aborted) return
      if (!current.uploaded) {
        setStage("uploading")
        try {
          await files.uploadExcel(current.fileId, current.file, (value) => {
            if (abort.signal.aborted) return
            setPercent(value)
            if (value >= 100) setStage("parsing")
          }, abort.signal)
        } catch (failure) {
          if (!(failure instanceof ApiError)) throw failure
          // 登记过期时保留选中的文件，下次重试重新登记。已上传的文件直接预览。
          if (failure.code === fileError.uploadExpired) current.fileId = ""
          if (failure.code !== fileError.alreadyUploaded) throw failure
        }
        current.uploaded = true
        void queryClient.invalidateQueries({ queryKey: ["files"] })
      }
      if (abort.signal.aborted) return
      setStage("parsing")
      const preview = await files.preview(current.fileId, undefined, undefined, undefined, abort.signal)
      if (abort.signal.aborted) return
      await ready.current({ fileId: current.fileId, preview }, current.file, abort.signal)
      if (!abort.signal.aborted) setStage("ready")
    } catch (failure) {
      if (abort.signal.aborted) return
      setError(failure)
      setStage("error")
    } finally {
      if (controller.current === abort) controller.current = null
    }
  }, [])

  const start = useCallback((file: File) => {
    if (controller.current) return
    attempt.current = { file, fileId: "", uploaded: false }
    return run(attempt.current)
  }, [run])
  const cancel = useCallback(() => {
    controller.current?.abort()
    controller.current = null
    setStage("idle")
  }, [])
  const reset = useCallback(() => {
    cancel()
    attempt.current = null
    setError(null)
    setPercent(0)
  }, [cancel])
  const retry = useCallback(() => {
    if (attempt.current) void run(attempt.current)
  }, [run])
  const active = ["validating", "info", "uploading", "parsing"].includes(stage)
  return { stage, percent, error, active, start, cancel, retry, reset }
}
