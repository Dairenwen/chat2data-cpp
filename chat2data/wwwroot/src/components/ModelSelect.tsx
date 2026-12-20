import * as Select from "@radix-ui/react-select"
import { Check, ChevronDown } from "lucide-react"
import { errorMessage } from "../api/client"
import type { ModelItem } from "../api/ai"

type Props = {
  models: ModelItem[] | undefined
  loading: boolean
  error: unknown
  value: string
  onChange: (modelConfigId: string) => void
  disabled?: boolean
}

export function ModelSelect({ models, loading, error, value, onChange, disabled }: Props) {
  if (loading) return <span className="text-xs text-muted-foreground" role="status">模型加载中…</span>
  if (error || !models?.length) {
    return (
      <span className="text-xs text-muted-foreground" role="alert" title={error ? errorMessage(error) : "服务端未返回可用模型"}>
        模型不可用
      </span>
    )
  }
  return (
    <Select.Root disabled={disabled} value={value} onValueChange={onChange}>
      <Select.Trigger
        aria-label="选择模型"
        className="inline-flex h-8 max-w-full items-center gap-1.5 rounded-full px-2 text-sm leading-none transition-ui [&>span:first-child]:truncate hover:bg-accent"
      >
        <Select.Value placeholder="选择模型" />
        <Select.Icon className="inline-flex size-4 shrink-0 items-center justify-center"><ChevronDown className="block size-4" aria-hidden="true" /></Select.Icon>
      </Select.Trigger>
      <Select.Portal>
        <Select.Content position="popper" side="top" sideOffset={4} className="z-50 min-w-48 rounded-xl border bg-popover p-1.5 shadow-float">
          <Select.Viewport>
            {models.map((model) => (
              <Select.Item
                key={model.modelConfigId}
                value={model.modelConfigId}
                className="flex cursor-pointer items-center gap-2 rounded-md px-2 py-1.5 text-sm outline-none data-[highlighted]:bg-accent"
              >
                <span className="min-w-0 flex-1">
                  <Select.ItemText>{model.modelName}</Select.ItemText>
                  {model.modelDesc && <span className="block text-xs text-muted-foreground">{model.modelDesc}</span>}
                </span>
                <Select.ItemIndicator className="inline-flex size-5 shrink-0 items-center justify-center"><Check className="block size-4" /></Select.ItemIndicator>
              </Select.Item>
            ))}
          </Select.Viewport>
        </Select.Content>
      </Select.Portal>
    </Select.Root>
  )
}
