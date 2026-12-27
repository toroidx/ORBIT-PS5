import { AlertCircle, Cpu, KeyRound, RefreshCw, ServerOff, Wifi, WifiOff } from "lucide-react";
import type { ConnectionStatus } from "../types/orbit";

interface ConnectionIndicatorProps {
  providerShortLabel: string;
  status: ConnectionStatus;
  onRefresh: () => void;
  compact?: boolean;
}

export function ConnectionIndicator({
  providerShortLabel,
  status,
  onRefresh,
  compact = false,
}: ConnectionIndicatorProps) {
  const toneClass =
    status.state === "connected" || status.state === "ready"
      ? "text-cyan-300"
      : status.state === "connecting"
        ? "text-blue-300"
        : status.state === "auth_failed"
          ? "text-rose-300"
          : status.state === "model_unavailable"
            ? "text-amber-300"
            : "text-slate-400";

  const Icon =
    status.state === "connected"
      ? Wifi
      : status.state === "ready"
        ? Cpu
        : status.state === "auth_failed"
          ? KeyRound
          : status.state === "model_unavailable"
            ? ServerOff
            : status.state === "connecting"
              ? AlertCircle
              : WifiOff;

  return (
    <div
      className={`flex items-center gap-2 text-xs ${compact ? "whitespace-nowrap" : "flex-wrap"}`}
      title={status.detail}
    >
      <Icon className={`h-3.5 w-3.5 shrink-0 ${toneClass}`} aria-hidden="true" />
      <span className="font-medium text-slate-200 whitespace-nowrap">{providerShortLabel}</span>
      <span aria-hidden="true" className="text-slate-600">
        ·
      </span>
      <span className={`${toneClass} whitespace-nowrap`}>
        {status.state === "connecting" ? "Connecting…" : status.label}
      </span>
      {typeof status.latencyMs === "number" && status.state === "connected" && (
        <>
          <span aria-hidden="true" className="text-slate-600">
            ·
          </span>
          <span className="font-mono tabular-nums text-slate-400 whitespace-nowrap">
            {status.latencyMs} ms
          </span>
        </>
      )}
      <button
        type="button"
        onClick={onRefresh}
        disabled={status.state === "connecting"}
        aria-label="Test AI server connection"
        className="ml-0.5 inline-flex h-6 w-6 items-center justify-center rounded-md text-slate-400 transition-colors hover:bg-white/5 hover:text-slate-200 focus-visible:outline-none focus-visible:ring-1 focus-visible:ring-cyan-400 disabled:opacity-40"
      >
        <RefreshCw className={`h-3 w-3 ${status.state === "connecting" ? "animate-spin" : ""}`} />
      </button>
    </div>
  );
}
