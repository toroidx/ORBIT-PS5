import {
  Download,
  Pin,
  Plus,
  RefreshCw,
  RotateCcw,
  Trash2,
  Upload,
  Volume2,
} from "lucide-react";
import { useRef, useState } from "react";
import { ENDPOINT_PRESETS, TONE_PRESETS } from "../data/defaults";
import { AI_PROVIDER_LIST } from "../services/ai/registry";
import type {
  ConnectionStatus,
  MemoryItem,
  OrbitSettings,
  VerbosityLevel,
} from "../types/orbit";

interface SettingsViewProps {
  settings: OrbitSettings;
  connectionStatus: ConnectionStatus;
  memories: MemoryItem[];
  storageUsageKB: number;
  ephemeralLocalToken: string;
  voiceSupport: {
    sttSupported: boolean;
    ttsSupported: boolean;
    availableVoices: SpeechSynthesisVoice[];
  };
  onUpdateSettings: (patch: Partial<OrbitSettings>) => void;
  onUpdateEphemeralToken: (value: string) => void;
  onTestConnection: () => void;
  onTestSpeech: () => void;
  onAddMemory: (text: string, category: MemoryItem["category"]) => void;
  onTogglePinMemory: (id: string) => void;
  onDeleteMemory: (id: string) => void;
  onExportBackup: () => void;
  onImportBackup: (raw: string) => boolean;
  onResetAllData: () => void;
}

export function SettingsView({
  settings,
  connectionStatus,
  memories,
  storageUsageKB,
  ephemeralLocalToken,
  voiceSupport,
  onUpdateSettings,
  onUpdateEphemeralToken,
  onTestConnection,
  onTestSpeech,
  onAddMemory,
  onTogglePinMemory,
  onDeleteMemory,
  onExportBackup,
  onImportBackup,
  onResetAllData,
}: SettingsViewProps) {
  const [newMemory, setNewMemory] = useState("");
  const [newMemoryCat, setNewMemoryCat] = useState<MemoryItem["category"]>("preference");
  const [backupFeedback, setBackupFeedback] = useState<string | null>(null);
  const [confirmReset, setConfirmReset] = useState(false);
  const fileInputRef = useRef<HTMLInputElement | null>(null);

  const handleAddMemory = (e: React.FormEvent) => {
    e.preventDefault();
    const cleaned = newMemory.trim();
    if (!cleaned) return;
    onAddMemory(cleaned, newMemoryCat);
    setNewMemory("");
  };

  const handleFileChange = (e: React.ChangeEvent<HTMLInputElement>) => {
    const file = e.target.files?.[0];
    if (!file) return;
    const reader = new FileReader();
    reader.onload = () => {
      const ok = onImportBackup(String(reader.result ?? ""));
      setBackupFeedback(ok ? "Backup restored locally." : "Invalid backup JSON file.");
      window.setTimeout(() => setBackupFeedback(null), 3000);
    };
    reader.readAsText(file);
    e.target.value = "";
  };

  const updateOpenAI = (patch: Partial<OrbitSettings["openAICompatible"]>) => {
    onUpdateSettings({
      openAICompatible: { ...settings.openAICompatible, ...patch },
    });
  };

  const updatePersonality = (patch: Partial<OrbitSettings["personality"]>) => {
    onUpdateSettings({
      personality: { ...settings.personality, ...patch },
    });
  };

  const updateVoice = (patch: Partial<OrbitSettings["voice"]>) => {
    onUpdateSettings({
      voice: { ...settings.voice, ...patch },
    });
  };

  return (
    <div className="mx-auto w-full max-w-4xl space-y-8 pb-24 md:pb-12">
      <div>
        <h1 className="text-2xl font-semibold tracking-tight text-slate-100">Settings</h1>
        <p className="mt-1 text-sm text-slate-400">
          Configure your AI backend, ORBIT personality, persistent local memory, and voice options.
        </p>
      </div>

      {/* 1. AI Provider & Endpoint */}
      <section className="space-y-5 rounded-2xl border border-white/10 bg-[#0d1118] p-5 sm:p-6">
        <div className="flex flex-col justify-between gap-3 sm:flex-row sm:items-center">
          <div>
            <h2 className="text-base font-semibold text-slate-100">AI provider & endpoint</h2>
            <p className="mt-0.5 text-xs text-slate-400">
              ORBIT&apos;s interface stays independent from the underlying model engine.
            </p>
          </div>
          <button
            type="button"
            onClick={onTestConnection}
            disabled={connectionStatus.state === "connecting"}
            className="inline-flex h-9 items-center justify-center gap-2 rounded-lg border border-white/10 bg-white/[0.04] px-3.5 text-xs font-medium text-slate-200 transition-colors hover:border-cyan-400/40 hover:text-cyan-200 disabled:opacity-50 whitespace-nowrap"
          >
            <RefreshCw
              className={`h-3.5 w-3.5 ${connectionStatus.state === "connecting" ? "animate-spin" : ""}`}
            />
            {settings.activeProvider === "openai-compatible" ? "Test /v1/models" : "Test connection"}
          </button>
        </div>

        {/* Provider cards */}
        <div className="grid grid-cols-1 gap-3 md:grid-cols-3">
          {AI_PROVIDER_LIST.map((provider) => {
            const active = settings.activeProvider === provider.id;
            return (
              <button
                key={provider.id}
                type="button"
                onClick={() => onUpdateSettings({ activeProvider: provider.id })}
                className={`flex flex-col rounded-xl border p-4 text-left transition-colors ${
                  active
                    ? "border-cyan-400/45 bg-cyan-500/[0.08]"
                    : "border-white/[0.08] bg-[#080c12] hover:border-white/20"
                }`}
              >
                <div className="flex items-center justify-between gap-2">
                  <span className="text-sm font-medium text-slate-100">{provider.label}</span>
                </div>
                <div className="mt-1 text-[11px] text-slate-500">
                  {provider.isLocal ? "Local / offline-first" : "Optional server proxy"}
                </div>
                <p className="mt-2 text-xs leading-relaxed text-slate-400">{provider.description}</p>
              </button>
            );
          })}
        </div>

        {/* Live status summary */}
        <div className="rounded-xl border border-white/[0.07] bg-[#080c12] px-4 py-3 text-xs">
          <div className="flex flex-wrap items-center gap-2">
            <span
              className={
                connectionStatus.state === "connected" || connectionStatus.state === "ready"
                  ? "font-medium text-cyan-300"
                  : connectionStatus.state === "auth_failed"
                    ? "font-medium text-rose-300"
                    : connectionStatus.state === "model_unavailable"
                      ? "font-medium text-amber-300"
                      : connectionStatus.state === "connecting"
                        ? "font-medium text-blue-300"
                        : "font-medium text-slate-300"
              }
            >
              {connectionStatus.state === "connecting" ? "Connecting…" : connectionStatus.label}
            </span>
            {typeof connectionStatus.httpStatus === "number" && (
              <>
                <span aria-hidden="true" className="text-slate-600">
                  ·
                </span>
                <span className="font-mono tabular-nums text-slate-400">
                  HTTP {connectionStatus.httpStatus}
                </span>
              </>
            )}
            {typeof connectionStatus.latencyMs === "number" && (
              <>
                <span aria-hidden="true" className="text-slate-600">
                  ·
                </span>
                <span className="font-mono tabular-nums text-slate-400">
                  {connectionStatus.latencyMs} ms
                </span>
              </>
            )}
          </div>
          <p className="mt-1 leading-relaxed text-slate-400">{connectionStatus.detail}</p>

          {(connectionStatus.diagnostic === "mixed-content" ||
            connectionStatus.diagnostic === "cors-or-network") && (
            <div className="mt-2.5 rounded-lg border border-amber-400/20 bg-amber-500/[0.06] px-3 py-2 text-[11px] leading-relaxed text-amber-100/90">
              {connectionStatus.diagnostic === "mixed-content" ? (
                <span>
                  This browser page is served over HTTPS, so mixed-content rules block direct requests
                  to plain <code className="font-mono">http://</code> LAN servers. No connection is
                  simulated — export and run ORBIT over local HTTP on your home network to talk
                  directly to PocketPal, or leave Offline Engine fallback enabled.
                </span>
              ) : (
                <span>
                  Browser CORS or network reachability blocked the request. Confirm PocketPal is
                  serving on your LAN IP, your phone and browser share the same Wi-Fi/hotspot, and
                  CORS headers are enabled for this origin.
                </span>
              )}
            </div>
          )}
        </div>

        {/* OpenAI-Compatible settings */}
        {settings.activeProvider === "openai-compatible" && (
          <div className="space-y-4 border-t border-white/[0.08] pt-5">
            <div>
              <span className="text-xs text-slate-400">Server preset</span>
              <div className="mt-2 flex flex-wrap gap-1.5">
                {ENDPOINT_PRESETS.map((preset) => (
                  <button
                    key={preset.id}
                    type="button"
                    onClick={() =>
                      updateOpenAI({
                        presetId: preset.id,
                        protocol: preset.protocol,
                        host: preset.host,
                        port: preset.port,
                        pathPrefix: preset.pathPrefix,
                        baseUrl: preset.defaultUrl,
                        model: preset.defaultModel || "",
                      })
                    }
                    className={`rounded-lg border px-3 py-1.5 text-xs transition-colors whitespace-nowrap ${
                      settings.openAICompatible.presetId === preset.id
                        ? "border-cyan-400/40 bg-cyan-500/15 text-cyan-200"
                        : "border-white/10 bg-[#080c12] text-slate-300 hover:border-white/25"
                    }`}
                  >
                    {preset.label}
                  </button>
                ))}
              </div>
              <p className="mt-2 text-xs text-slate-500">
                {ENDPOINT_PRESETS.find((p) => p.id === settings.openAICompatible.presetId)?.note}
              </p>
            </div>

            {/* Configurable LAN IP / host, port, protocol, path */}
            <div className="grid grid-cols-2 gap-3 sm:grid-cols-12">
              <label className="col-span-1 text-xs text-slate-400 sm:col-span-2">
                Protocol
                <select
                  value={settings.openAICompatible.protocol}
                  onChange={(e) => {
                    const protocol = e.target.value === "https" ? "https" : "http";
                    const host = settings.openAICompatible.host.trim();
                    const port = settings.openAICompatible.port.trim();
                    const path = settings.openAICompatible.pathPrefix.trim() || "/v1";
                    const normalizedPath = path.startsWith("/") ? path : `/${path}`;
                    updateOpenAI({
                      protocol,
                      baseUrl: host ? `${protocol}://${host}${port ? `:${port}` : ""}${normalizedPath}` : "",
                    });
                  }}
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-2.5 font-mono text-xs text-slate-100 focus:border-cyan-400/50 focus:outline-none"
                >
                  <option value="http">http</option>
                  <option value="https">https</option>
                </select>
              </label>

              <label className="col-span-2 text-xs text-slate-400 sm:col-span-5">
                LAN IP or hostname
                <input
                  type="text"
                  value={settings.openAICompatible.host}
                  onChange={(e) => {
                    const host = e.target.value;
                    const cleanHost = host.trim().replace(/^https?:\/\//i, "").replace(/\/+$/, "");
                    const port = settings.openAICompatible.port.trim();
                    const path = settings.openAICompatible.pathPrefix.trim() || "/v1";
                    const normalizedPath = path.startsWith("/") ? path : `/${path}`;
                    updateOpenAI({
                      host,
                      baseUrl: cleanHost
                        ? `${settings.openAICompatible.protocol}://${cleanHost}${port ? `:${port}` : ""}${normalizedPath}`
                        : "",
                    });
                  }}
                  placeholder="192.168.1.50"
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 font-mono text-xs text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>

              <label className="col-span-1 text-xs text-slate-400 sm:col-span-2">
                Port
                <input
                  type="text"
                  value={settings.openAICompatible.port}
                  onChange={(e) => {
                    const port = e.target.value.replace(/[^\d]/g, "");
                    const cleanHost = settings.openAICompatible.host.trim().replace(/^https?:\/\//i, "").replace(/\/+$/, "");
                    const path = settings.openAICompatible.pathPrefix.trim() || "/v1";
                    const normalizedPath = path.startsWith("/") ? path : `/${path}`;
                    updateOpenAI({
                      port,
                      baseUrl: cleanHost
                        ? `${settings.openAICompatible.protocol}://${cleanHost}${port ? `:${port}` : ""}${normalizedPath}`
                        : "",
                    });
                  }}
                  placeholder="8080"
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 font-mono text-xs tabular-nums text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>

              <label className="col-span-1 text-xs text-slate-400 sm:col-span-3">
                API path
                <input
                  type="text"
                  value={settings.openAICompatible.pathPrefix}
                  onChange={(e) => {
                    const pathPrefix = e.target.value;
                    const cleanHost = settings.openAICompatible.host.trim().replace(/^https?:\/\//i, "").replace(/\/+$/, "");
                    const port = settings.openAICompatible.port.trim();
                    const normalizedPath = pathPrefix.trim()
                      ? pathPrefix.trim().startsWith("/")
                        ? pathPrefix.trim().replace(/\/+$/, "")
                        : `/${pathPrefix.trim().replace(/\/+$/, "")}`
                      : "/v1";
                    updateOpenAI({
                      pathPrefix,
                      baseUrl: cleanHost
                        ? `${settings.openAICompatible.protocol}://${cleanHost}${port ? `:${port}` : ""}${normalizedPath}`
                        : "",
                    });
                  }}
                  placeholder="/v1"
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 font-mono text-xs text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>
            </div>

            <div className="grid grid-cols-1 gap-4 sm:grid-cols-2">
              <div className="text-xs text-slate-400">
                Resolved endpoint
                <div className="mt-1.5 flex h-10 items-center truncate rounded-lg border border-white/[0.08] bg-[#06090e] px-3 font-mono text-xs text-cyan-200/90">
                  {settings.openAICompatible.baseUrl || "Enter LAN IP or hostname"}
                </div>
              </div>

              <label className="text-xs text-slate-400">
                Model ID
                <input
                  type="text"
                  value={settings.openAICompatible.model}
                  onChange={(e) => updateOpenAI({ model: e.target.value })}
                  placeholder="Auto-filled from /v1/models"
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 font-mono text-xs text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>
            </div>

            {/* Discovered models from /v1/models */}
            {connectionStatus.models && connectionStatus.models.length > 0 && (
              <div className="space-y-1.5 rounded-xl border border-cyan-400/20 bg-cyan-500/[0.04] p-3">
                <div className="text-[11px] font-medium text-cyan-200">
                  Available model IDs returned by /v1/models (click to select):
                </div>
                <div className="flex flex-wrap gap-1.5">
                  {connectionStatus.models.map((m) => (
                    <button
                      key={m}
                      type="button"
                      onClick={() => updateOpenAI({ model: m })}
                      className={`rounded-md border px-2.5 py-1 font-mono text-[11px] transition-colors ${
                        settings.openAICompatible.model === m
                          ? "border-cyan-400 bg-cyan-500/20 text-cyan-100"
                          : "border-white/12 bg-[#080c12] text-slate-200 hover:border-cyan-400/45"
                      }`}
                    >
                      {m}
                    </button>
                  ))}
                </div>
              </div>
            )}

            {/* Optional API-key auth */}
            <div className="space-y-3 rounded-xl border border-white/[0.08] bg-[#080c12] p-4">
              <div className="flex flex-col justify-between gap-2 sm:flex-row sm:items-center">
                <label className="flex items-center gap-2.5 text-xs font-medium text-slate-200">
                  <input
                    type="checkbox"
                    checked={settings.openAICompatible.requireToken}
                    onChange={(e) => {
                      const enabled = e.target.checked;
                      updateOpenAI({ requireToken: enabled });
                      if (!enabled) onUpdateEphemeralToken("");
                    }}
                    className="h-4 w-4 accent-cyan-400"
                  />
                  Use optional API-key authentication (Bearer token)
                </label>
                <span className="text-[11px] text-slate-500">Memory only · never exported</span>
              </div>

              {settings.openAICompatible.requireToken && (
                <label className="block text-xs text-slate-400">
                  Local server API key
                  <input
                    type="password"
                    value={ephemeralLocalToken}
                    onChange={(e) => onUpdateEphemeralToken(e.target.value)}
                    autoComplete="off"
                    placeholder="Bearer token for your PocketPal / LAN server"
                    className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#0d1118] px-3 font-mono text-xs text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
                  />
                </label>
              )}
            </div>

            <div className="grid grid-cols-1 gap-4 sm:grid-cols-2 lg:grid-cols-4">
              <label className="text-xs text-slate-400">
                Temperature ({settings.openAICompatible.temperature.toFixed(1)})
                <input
                  type="range"
                  min={0}
                  max={1.4}
                  step={0.1}
                  value={settings.openAICompatible.temperature}
                  onChange={(e) => updateOpenAI({ temperature: Number(e.target.value) })}
                  className="mt-2.5 w-full accent-cyan-400"
                />
              </label>

              <label className="text-xs text-slate-400">
                Max tokens
                <input
                  type="number"
                  min={64}
                  max={4096}
                  step={64}
                  value={settings.openAICompatible.maxTokens}
                  onChange={(e) =>
                    updateOpenAI({ maxTokens: Math.max(64, Number(e.target.value) || 512) })
                  }
                  className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 font-mono text-xs tabular-nums text-slate-100 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>

              <label className="flex items-center gap-2.5 self-end pb-2 text-xs text-slate-300">
                <input
                  type="checkbox"
                  checked={settings.openAICompatible.useStreaming}
                  onChange={(e) => updateOpenAI({ useStreaming: e.target.checked })}
                  className="h-4 w-4 accent-cyan-400"
                />
                Stream (SSE)
              </label>

              <label className="flex items-center gap-2.5 self-end pb-2 text-xs text-slate-300">
                <input
                  type="checkbox"
                  checked={settings.openAICompatible.autoFallbackToOffline}
                  onChange={(e) => updateOpenAI({ autoFallbackToOffline: e.target.checked })}
                  className="h-4 w-4 accent-cyan-400"
                />
                Offline fallback
              </label>
            </div>
          </div>
        )}

        {/* Gemini proxy options (never asks for API key!) */}
        {settings.activeProvider === "gemini-proxy" && (
          <div className="space-y-3 border-t border-white/[0.08] pt-5">
            <label className="block max-w-xs text-xs text-slate-400">
              Server proxy model
              <select
                value={settings.geminiModel}
                onChange={(e) =>
                  onUpdateSettings({
                    geminiModel: e.target.value as OrbitSettings["geminiModel"],
                  })
                }
                className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 font-mono text-xs text-slate-100 focus:border-cyan-400/50 focus:outline-none"
              >
                <option value="gemini-helium">gemini-helium</option>
                <option value="gemini-3.5-flash-lite">gemini-3.5-flash-lite</option>
              </select>
            </label>
            <p className="text-xs leading-relaxed text-slate-400">
              Requests go through your app server (<code className="font-mono text-cyan-200">/api/chat</code>).
              No API key is stored in the browser; server credentials are managed externally via
              Settings &gt; Secrets.
            </p>
          </div>
        )}
      </section>

      {/* 2. Personality */}
      <section className="space-y-5 rounded-2xl border border-white/10 bg-[#0d1118] p-5 sm:p-6">
        <div>
          <h2 className="text-base font-semibold text-slate-100">Personality</h2>
          <p className="mt-0.5 text-xs text-slate-400">
            Tune how ORBIT responds across any connected model.
          </p>
        </div>

        <div className="grid grid-cols-1 gap-4 sm:grid-cols-2">
          <label className="text-xs text-slate-400">
            Assistant name
            <input
              type="text"
              value={settings.personality.assistantName}
              onChange={(e) => updatePersonality({ assistantName: e.target.value })}
              className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 focus:border-cyan-400/50 focus:outline-none"
            />
          </label>

          <div className="text-xs text-slate-400">
            Response length
            <div className="mt-1.5 grid grid-cols-3 gap-1 rounded-lg border border-white/10 bg-[#080c12] p-1">
              {(["brief", "balanced", "detailed"] as VerbosityLevel[]).map((level) => (
                <button
                  key={level}
                  type="button"
                  onClick={() => updatePersonality({ verbosity: level })}
                  className={`rounded-md py-1.5 text-xs capitalize transition-colors ${
                    settings.personality.verbosity === level
                      ? "bg-white/10 font-medium text-slate-100"
                      : "text-slate-400 hover:text-slate-200"
                  }`}
                >
                  {level}
                </button>
              ))}
            </div>
          </div>
        </div>

        <div className="grid grid-cols-1 gap-2.5 sm:grid-cols-2">
          {TONE_PRESETS.map((preset) => {
            const active = settings.personality.tonePreset === preset.id;
            return (
              <button
                key={preset.id}
                type="button"
                onClick={() => updatePersonality({ tonePreset: preset.id })}
                className={`rounded-xl border p-3.5 text-left transition-colors ${
                  active
                    ? "border-cyan-400/45 bg-cyan-500/[0.08]"
                    : "border-white/[0.08] bg-[#080c12] hover:border-white/20"
                }`}
              >
                <div className="text-sm font-medium text-slate-100">{preset.label}</div>
                <p className="mt-1 text-xs text-slate-400">{preset.summary}</p>
              </button>
            );
          })}
        </div>

        <label className="block text-xs text-slate-400">
          Custom system instructions
          <textarea
            rows={3}
            value={settings.personality.customInstructions}
            onChange={(e) => updatePersonality({ customInstructions: e.target.value })}
            className="mt-1.5 w-full rounded-lg border border-white/10 bg-[#080c12] p-3 text-sm leading-relaxed text-slate-100 focus:border-cyan-400/50 focus:outline-none"
          />
        </label>
      </section>

      {/* 3. Persistent Local Memory */}
      <section className="space-y-4 rounded-2xl border border-white/10 bg-[#0d1118] p-5 sm:p-6">
        <div className="flex flex-col justify-between gap-3 sm:flex-row sm:items-center">
          <div>
            <h2 className="text-base font-semibold text-slate-100">Local memory bank</h2>
            <p className="mt-0.5 text-xs text-slate-400">
              Saved only in this browser. Included in context when enabled.
            </p>
          </div>
          <label className="flex items-center gap-2 text-xs text-slate-300 whitespace-nowrap">
            <input
              type="checkbox"
              checked={settings.includeMemoryInContext}
              onChange={(e) =>
                onUpdateSettings({ includeMemoryInContext: e.target.checked })
              }
              className="h-4 w-4 accent-cyan-400"
            />
            Inject into context
          </label>
        </div>

        <form onSubmit={handleAddMemory} className="flex flex-col gap-2 sm:flex-row">
          <input
            type="text"
            value={newMemory}
            onChange={(e) => setNewMemory(e.target.value)}
            placeholder="Remember a preference, build rule, or hardware note…"
            className="h-10 flex-1 rounded-lg border border-white/10 bg-[#080c12] px-3 text-sm text-slate-100 placeholder:text-slate-600 focus:border-cyan-400/50 focus:outline-none"
          />
          <select
            value={newMemoryCat}
            onChange={(e) => setNewMemoryCat(e.target.value as MemoryItem["category"])}
            className="h-10 rounded-lg border border-white/10 bg-[#080c12] px-3 text-xs text-slate-200 focus:border-cyan-400/50 focus:outline-none"
          >
            <option value="preference">Preference</option>
            <option value="game">Game</option>
            <option value="hardware">Hardware</option>
            <option value="general">General</option>
          </select>
          <button
            type="submit"
            className="inline-flex h-10 items-center justify-center gap-1.5 rounded-lg bg-cyan-500 px-4 text-sm font-medium text-slate-950 hover:bg-cyan-400 whitespace-nowrap"
          >
            <Plus className="h-4 w-4" />
            Save
          </button>
        </form>

        <div className="divide-y divide-white/[0.06] rounded-xl border border-white/[0.08] bg-[#080c12]">
          {memories.length === 0 ? (
            <p className="px-4 py-4 text-xs text-slate-500">No local memories stored yet.</p>
          ) : (
            memories.map((item) => (
              <div key={item.id} className="flex items-start gap-3 px-4 py-3">
                <div className="min-w-0 flex-1">
                  <p className="text-sm text-slate-200">{item.text}</p>
                  <div className="mt-1 text-[11px] text-slate-500">
                    <span className="capitalize">{item.category}</span>
                    {item.pinned && (
                      <>
                        <span aria-hidden="true"> · </span>
                        <span className="text-cyan-300">Pinned</span>
                      </>
                    )}
                  </div>
                </div>
                <button
                  type="button"
                  onClick={() => onTogglePinMemory(item.id)}
                  aria-label={item.pinned ? "Unpin memory" : "Pin memory"}
                  className={`inline-flex h-8 w-8 items-center justify-center rounded-lg transition-colors ${
                    item.pinned ? "text-cyan-300" : "text-slate-500 hover:text-slate-200"
                  }`}
                >
                  <Pin className="h-3.5 w-3.5" />
                </button>
                <button
                  type="button"
                  onClick={() => onDeleteMemory(item.id)}
                  aria-label="Delete memory"
                  className="inline-flex h-8 w-8 items-center justify-center rounded-lg text-slate-500 hover:text-rose-300"
                >
                  <Trash2 className="h-3.5 w-3.5" />
                </button>
              </div>
            ))
          )}
        </div>
      </section>

      {/* 4. Voice & Speech */}
      <section className="space-y-4 rounded-2xl border border-white/10 bg-[#0d1118] p-5 sm:p-6">
        <div className="flex flex-col justify-between gap-2 sm:flex-row sm:items-center">
          <div>
            <h2 className="text-base font-semibold text-slate-100">Voice & speech</h2>
            <p className="mt-0.5 text-xs text-slate-400">
              Speech input: {voiceSupport.sttSupported ? "Supported" : "Unavailable in this browser"} ·{" "}
              Text-to-speech: {voiceSupport.ttsSupported ? "Supported" : "Unavailable in this browser"}
            </p>
          </div>
          {voiceSupport.ttsSupported && (
            <button
              type="button"
              onClick={onTestSpeech}
              className="inline-flex h-9 items-center justify-center gap-1.5 rounded-lg border border-white/10 px-3.5 text-xs text-slate-200 hover:border-cyan-400/40 whitespace-nowrap"
            >
              <Volume2 className="h-3.5 w-3.5" />
              Test voice
            </button>
          )}
        </div>

        <div className="grid grid-cols-1 gap-4 sm:grid-cols-2">
          <label className="flex items-center gap-2.5 text-xs text-slate-300">
            <input
              type="checkbox"
              checked={settings.voice.ttsEnabled}
              onChange={(e) => updateVoice({ ttsEnabled: e.target.checked })}
              className="h-4 w-4 accent-cyan-400"
            />
            Enable text-to-speech controls
          </label>
          <label className="flex items-center gap-2.5 text-xs text-slate-300">
            <input
              type="checkbox"
              checked={settings.voice.autoSpeak}
              disabled={!voiceSupport.ttsSupported || !settings.voice.ttsEnabled}
              onChange={(e) => updateVoice({ autoSpeak: e.target.checked })}
              className="h-4 w-4 accent-cyan-400 disabled:opacity-40"
            />
            Automatically speak replies
          </label>
        </div>

        {voiceSupport.ttsSupported && (
          <div className="grid grid-cols-1 gap-4 sm:grid-cols-3">
            <label className="text-xs text-slate-400 sm:col-span-1">
              Voice
              <select
                value={settings.voice.voiceURI}
                onChange={(e) => updateVoice({ voiceURI: e.target.value })}
                className="mt-1.5 h-10 w-full rounded-lg border border-white/10 bg-[#080c12] px-2.5 text-xs text-slate-100 focus:border-cyan-400/50 focus:outline-none"
              >
                <option value="">System default</option>
                {voiceSupport.availableVoices.map((voice, index) => {
                  const optionId = `${voice.voiceURI}||${voice.lang}||${voice.name}`;
                  return (
                    <option key={`${optionId}||${index}`} value={optionId}>
                      {voice.name} ({voice.lang})
                    </option>
                  );
                })}
              </select>
            </label>

            <label className="text-xs text-slate-400">
              Speed ({settings.voice.rate.toFixed(2)}×)
              <input
                type="range"
                min={0.7}
                max={1.5}
                step={0.05}
                value={settings.voice.rate}
                onChange={(e) => updateVoice({ rate: Number(e.target.value) })}
                className="mt-2.5 w-full accent-cyan-400"
              />
            </label>

            <label className="text-xs text-slate-400">
              Pitch ({settings.voice.pitch.toFixed(2)})
              <input
                type="range"
                min={0.7}
                max={1.3}
                step={0.04}
                value={settings.voice.pitch}
                onChange={(e) => updateVoice({ pitch: Number(e.target.value) })}
                className="mt-2.5 w-full accent-cyan-400"
              />
            </label>
          </div>
        )}
      </section>

      {/* 5. Local Data & Backup */}
      <section className="space-y-4 rounded-2xl border border-white/10 bg-[#0d1118] p-5 sm:p-6">
        <div className="flex flex-wrap items-center justify-between gap-2">
          <div>
            <h2 className="text-base font-semibold text-slate-100">Local storage & backup</h2>
            <p className="mt-0.5 text-xs text-slate-400">
              Stored in this browser · <span className="font-mono tabular-nums">{storageUsageKB} KB</span> used
            </p>
          </div>
          {backupFeedback && <span className="text-xs text-cyan-300">{backupFeedback}</span>}
        </div>

        <div className="flex flex-wrap gap-2.5">
          <button
            type="button"
            onClick={onExportBackup}
            className="inline-flex h-10 items-center gap-2 rounded-lg border border-white/10 bg-white/[0.04] px-4 text-xs font-medium text-slate-200 hover:bg-white/[0.08]"
          >
            <Download className="h-3.5 w-3.5" />
            Export JSON
          </button>

          <button
            type="button"
            onClick={() => fileInputRef.current?.click()}
            className="inline-flex h-10 items-center gap-2 rounded-lg border border-white/10 bg-white/[0.04] px-4 text-xs font-medium text-slate-200 hover:bg-white/[0.08]"
          >
            <Upload className="h-3.5 w-3.5" />
            Import JSON
          </button>
          <input
            ref={fileInputRef}
            type="file"
            accept="application/json"
            onChange={handleFileChange}
            className="hidden"
          />

          {confirmReset ? (
            <div className="flex items-center gap-2">
              <button
                type="button"
                onClick={() => {
                  onResetAllData();
                  setConfirmReset(false);
                }}
                className="inline-flex h-10 items-center gap-1.5 rounded-lg bg-rose-500/90 px-4 text-xs font-medium text-white hover:bg-rose-500"
              >
                Confirm reset
              </button>
              <button
                type="button"
                onClick={() => setConfirmReset(false)}
                className="h-10 rounded-lg border border-white/10 px-3 text-xs text-slate-300 hover:bg-white/5"
              >
                Cancel
              </button>
            </div>
          ) : (
            <button
              type="button"
              onClick={() => setConfirmReset(true)}
              className="inline-flex h-10 items-center gap-2 rounded-lg border border-white/10 px-4 text-xs text-slate-400 hover:border-rose-400/30 hover:text-rose-300"
            >
              <RotateCcw className="h-3.5 w-3.5" />
              Reset local data
            </button>
          )}
        </div>
      </section>
    </div>
  );
}
