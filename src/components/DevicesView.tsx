import { CheckCircle2, CircleDashed, Gamepad2, Laptop, Smartphone, ArrowRight } from "lucide-react";
import type { ConnectionStatus, DeviceProfile } from "../types/orbit";

interface DevicesViewProps {
  devices: DeviceProfile[];
  connectionStatus: ConnectionStatus;
  activeEndpointUrl: string;
  activeProviderId: string;
  onUpdateDevice: (id: DeviceProfile["id"], patch: Partial<DeviceProfile>) => void;
  onApplyPocketPalEndpoint: (
    host: string,
    port: string,
    presetId: "pocketpal" | "ollama",
  ) => void;
}

export function DevicesView({
  devices,
  connectionStatus,
  activeEndpointUrl,
  activeProviderId,
  onUpdateDevice,
  onApplyPocketPalEndpoint,
}: DevicesViewProps) {
  const iconFor = (id: DeviceProfile["id"]) => {
    if (id === "ps5") return Gamepad2;
    if (id === "phone") return Smartphone;
    return Laptop;
  };

  return (
    <div className="mx-auto w-full max-w-6xl space-y-6 pb-24 md:pb-12">
      <div>
        <h1 className="text-2xl font-semibold tracking-tight text-slate-100">
          Device Connections
        </h1>
        <p className="mt-1 max-w-2xl text-sm text-slate-400">
          Manage your PS5, OnePlus phone, and laptop setup. Each card clearly marks what works today
          versus planned or manual placeholders.
        </p>
      </div>

      <div className="grid grid-cols-1 gap-5 lg:grid-cols-3">
        {devices.map((device) => {
          const Icon = iconFor(device.id);
          const builtUrl =
            device.ipAddress && device.port
              ? `http://${device.ipAddress.trim()}:${device.port.trim()}/v1`
              : "";
          const isCurrentEndpoint =
            builtUrl &&
            activeProviderId === "openai-compatible" &&
            activeEndpointUrl.replace(/\/+$/, "") === builtUrl;

          return (
            <section
              key={device.id}
              className="flex flex-col rounded-2xl border border-white/10 bg-[#0d1118] p-5"
            >
              <div className="flex items-start gap-3">
                <div className="flex h-10 w-10 shrink-0 items-center justify-center rounded-xl border border-white/10 bg-white/[0.04] text-cyan-300">
                  <Icon className="h-5 w-5" aria-hidden="true" />
                </div>
                <div className="min-w-0">
                  <h2 className="text-base font-semibold text-slate-100">{device.name}</h2>
                  <p className="mt-0.5 text-xs text-slate-400">{device.subtitle}</p>
                </div>
              </div>

              <div className="mt-4 flex items-center gap-2 text-xs">
                <span
                  className={
                    device.isSimulated
                      ? "text-amber-300"
                      : isCurrentEndpoint && connectionStatus.state === "connected"
                        ? "text-cyan-300"
                        : isCurrentEndpoint && connectionStatus.state === "auth_failed"
                          ? "text-rose-300"
                          : isCurrentEndpoint && connectionStatus.state === "model_unavailable"
                            ? "text-amber-300"
                            : isCurrentEndpoint && connectionStatus.state === "connecting"
                              ? "text-blue-300"
                              : "text-slate-400"
                  }
                >
                  {device.isSimulated
                    ? "Manual placeholder · No console access"
                    : isCurrentEndpoint
                      ? connectionStatus.state === "connecting"
                        ? "Connecting…"
                        : connectionStatus.label
                      : device.connectionLabel}
                </span>
              </div>

              <p className="mt-2.5 text-xs leading-relaxed text-slate-400">{device.endpointNote}</p>

              {/* Interactive LAN endpoint builder for Phone & Laptop */}
              {device.id !== "ps5" && (
                <div className="mt-4 space-y-3 rounded-xl border border-white/[0.08] bg-[#080c12] p-3.5">
                  <div className="grid grid-cols-3 gap-2">
                    <label className="col-span-2 text-[11px] text-slate-400">
                      Host / LAN IP
                      <input
                        type="text"
                        value={device.ipAddress}
                        onChange={(e) => onUpdateDevice(device.id, { ipAddress: e.target.value })}
                        placeholder={device.id === "phone" ? "192.168.1.50" : "localhost"}
                        className="mt-1 h-9 w-full rounded-lg border border-white/10 bg-[#0d1118] px-2.5 font-mono text-xs text-slate-100 focus:border-cyan-400/50 focus:outline-none"
                      />
                    </label>
                    <label className="text-[11px] text-slate-400">
                      Port
                      <input
                        type="text"
                        value={device.port}
                        onChange={(e) => onUpdateDevice(device.id, { port: e.target.value })}
                        placeholder={device.id === "phone" ? "8080" : "11434"}
                        className="mt-1 h-9 w-full rounded-lg border border-white/10 bg-[#0d1118] px-2.5 font-mono text-xs tabular-nums text-slate-100 focus:border-cyan-400/50 focus:outline-none"
                      />
                    </label>
                  </div>

                  {builtUrl && (
                    <div className="truncate font-mono text-[11px] text-cyan-200/80">{builtUrl}</div>
                  )}

                  <button
                    type="button"
                    disabled={!builtUrl}
                    onClick={() =>
                      onApplyPocketPalEndpoint(
                        device.ipAddress.trim(),
                        device.port.trim(),
                        device.id === "phone" ? "pocketpal" : "ollama",
                      )
                    }
                    className="inline-flex h-9 w-full items-center justify-center gap-1.5 rounded-lg bg-white/[0.06] text-xs font-medium text-slate-100 transition-colors hover:bg-cyan-500/15 hover:text-cyan-200 disabled:opacity-40"
                  >
                    Use & test endpoint
                    <ArrowRight className="h-3.5 w-3.5" />
                  </button>
                </div>
              )}

              {/* Implemented vs Placeholder checklist */}
              <div className="mt-5 flex-1 space-y-2.5 border-t border-white/[0.08] pt-4">
                <div className="text-xs font-medium text-slate-300">Capabilities</div>
                <ul className="space-y-2.5">
                  {device.capabilities.map((cap) => (
                    <li key={cap.label} className="flex items-start gap-2.5">
                      {cap.implemented ? (
                        <CheckCircle2
                          className="mt-0.5 h-3.5 w-3.5 shrink-0 text-cyan-400"
                          aria-hidden="true"
                        />
                      ) : (
                        <CircleDashed
                          className="mt-0.5 h-3.5 w-3.5 shrink-0 text-slate-500"
                          aria-hidden="true"
                        />
                      )}
                      <div className="min-w-0">
                        <div className="text-xs text-slate-200">
                          {cap.label}
                          <span className="ml-1.5 text-[11px] text-slate-500">
                            {cap.implemented ? "· Implemented" : "· Planned / manual"}
                          </span>
                        </div>
                        <p className="mt-0.5 text-[11px] leading-snug text-slate-400">
                          {cap.detail}
                        </p>
                      </div>
                    </li>
                  ))}
                </ul>
              </div>

              {/* Editable notes */}
              <label className="mt-4 block border-t border-white/[0.08] pt-4 text-[11px] text-slate-400">
                Setup notes
                <textarea
                  rows={2}
                  value={device.notes}
                  onChange={(e) => onUpdateDevice(device.id, { notes: e.target.value })}
                  className="mt-1.5 w-full rounded-lg border border-white/10 bg-[#080c12] p-2.5 text-xs leading-relaxed text-slate-200 focus:border-cyan-400/50 focus:outline-none"
                />
              </label>
            </section>
          );
        })}
      </div>

      {/* PocketPal setup guidance */}
      <section className="rounded-2xl border border-white/10 bg-[#0d1118] p-5 sm:p-6">
        <h2 className="text-base font-semibold text-slate-100">
          Connecting PocketPal on OnePlus (LAN checklist)
        </h2>
        <div className="mt-4 grid grid-cols-1 gap-4 text-xs leading-relaxed text-slate-300 md:grid-cols-3">
          <div>
            <div className="font-medium text-slate-100">1. Share the same network</div>
            <p className="mt-1 text-slate-400">
              Connect your laptop/browser and your OnePlus phone to the same home Wi-Fi or turn on
              your phone&apos;s personal hotspot.
            </p>
          </div>
          <div>
            <div className="font-medium text-slate-100">2. Start the OpenAI-compatible server</div>
            <p className="mt-1 text-slate-400">
              Load a small quantized model in PocketPal (or Termux + llama.cpp server), enable its
              local HTTP server, and copy the LAN IP + port shown on screen.
            </p>
          </div>
          <div>
            <div className="font-medium text-slate-100">3. Mind HTTPS mixed content</div>
            <p className="mt-1 text-slate-400">
              A browser running on HTTPS blocks plain <code className="font-mono text-cyan-200">http://192.168.x.x</code>{" "}
              requests. Run ORBIT locally over HTTP on your home network when talking directly to a
              phone server.
            </p>
          </div>
        </div>
      </section>
    </div>
  );
}
