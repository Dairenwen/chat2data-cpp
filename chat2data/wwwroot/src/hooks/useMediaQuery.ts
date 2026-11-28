import { useCallback, useSyncExternalStore } from "react"

// 主题和动效偏好随系统设置同步，组件卸载时释放监听。
export function useMediaQuery(query: string) {
  const subscribe = useCallback((update: () => void) => {
    const media = window.matchMedia(query)
    media.addEventListener("change", update)
    return () => media.removeEventListener("change", update)
  }, [query])
  return useSyncExternalStore(subscribe, () => window.matchMedia(query).matches)
}
