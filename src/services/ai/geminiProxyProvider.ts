import type { ConnectionStatus, OrbitSettings } from "../../types/orbit";
import type { AIProvider, ProviderChatRequest, ProviderChatResponse } from "./types";

export const geminiProxyProvider: AIProvider = {
  id: "gemini-proxy",
  label: "Gemini (Server Proxy)",
  shortLabel: "Gemini Proxy",
  description:
    "Optional cloud provider routed through the app backend. Uses the server-side GEMINI_API_KEY without exposing credentials in the browser.",
  isLocal: false,
  requiresServer: true,

  async checkConnection(): Promise<ConnectionStatus> {
    const startedAt = Date.now();
    try {
      const response = await fetch("/api/gemini/status");
      const latencyMs = Date.now() - startedAt;
      if (!response.ok) {
        return {
          state: response.status === 401 || response.status === 403 ? "auth_failed" : "disconnected",
          label: response.status === 401 || response.status === 403 ? "Authentication failed" : "Disconnected",
          detail: `Backend returned HTTP ${response.status}`,
          diagnostic: response.status === 401 || response.status === 403 ? "auth" : "http-error",
          httpStatus: response.status,
          latencyMs,
          checkedAt: Date.now(),
        };
      }

      const data = (await response.json()) as { configured: boolean; model?: string };
      if (!data.configured) {
        return {
          state: "auth_failed",
          label: "Authentication failed",
          detail: "Server GEMINI_API_KEY is not configured. Check Settings > Secrets or use a local provider.",
          diagnostic: "auth",
          latencyMs,
          checkedAt: Date.now(),
        };
      }

      return {
        state: "connected",
        label: "Connected",
        detail: `Server-side route active · Default model: ${data.model ?? "gemini-helium"}`,
        diagnostic: "none",
        latencyMs,
        models: ["gemini-helium", "gemini-3.5-flash-lite"],
        checkedAt: Date.now(),
      };
    } catch {
      return {
        state: "disconnected",
        label: "Disconnected",
        detail: "The app backend could not be reached. Switch to Offline Engine to keep working.",
        diagnostic: "cors-or-network",
        checkedAt: Date.now(),
      };
    }
  },

  async sendMessage(request: ProviderChatRequest): Promise<ProviderChatResponse> {
    const { messages, systemInstruction, settings, signal, onToken } = request;
    const startedAt = Date.now();

    const response = await fetch("/api/chat", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        messages: messages.slice(-24),
        systemInstruction,
        model: settings.geminiModel,
      }),
      signal,
    });

    const data = (await response.json().catch(() => ({}))) as {
      text?: string;
      model?: string;
      latencyMs?: number;
      error?: string;
    };

    if (!response.ok) {
      throw new Error(data.error || `Gemini proxy error (HTTP ${response.status}).`);
    }

    if (!data.text?.trim()) {
      throw new Error("The server proxy returned an empty response.");
    }

    const text = data.text.trim();
    onToken?.(text);

    return {
      text,
      provider: "gemini-proxy",
      model: data.model ?? settings.geminiModel,
      latencyMs: data.latencyMs ?? Date.now() - startedAt,
    };
  },
};
