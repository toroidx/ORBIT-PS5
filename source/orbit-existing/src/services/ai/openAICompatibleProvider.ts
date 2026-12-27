import type {
  AIProviderId,
  ConnectionDiagnostic,
  ConnectionState,
  ConnectionStatus,
  OpenAICompatibleConfig,
  OrbitSettings,
} from "../../types/orbit";
import type { AIProvider, ProviderChatRequest, ProviderChatResponse } from "./types";

export class LocalProviderError extends Error {
  connectionState: Extract<ConnectionState, "disconnected" | "auth_failed" | "model_unavailable">;
  diagnostic: ConnectionDiagnostic;
  httpStatus?: number;

  constructor(
    message: string,
    options: {
      connectionState: Extract<ConnectionState, "disconnected" | "auth_failed" | "model_unavailable">;
      diagnostic: ConnectionDiagnostic;
      httpStatus?: number;
    },
  ) {
    super(message);
    this.name = "LocalProviderError";
    this.connectionState = options.connectionState;
    this.diagnostic = options.diagnostic;
    this.httpStatus = options.httpStatus;
  }
}

export function buildOpenAIEndpointUrl(
  parts: Pick<OpenAICompatibleConfig, "protocol" | "host" | "port" | "pathPrefix">,
): string {
  const host = parts.host.trim().replace(/^https?:\/\//i, "").replace(/\/+$/, "");
  if (!host) return "";
  const port = parts.port.trim().replace(/^:/, "").replace(/\/+$/, "");
  const rawPath = parts.pathPrefix.trim() || "/v1";
  const pathPrefix = rawPath.startsWith("/") ? rawPath.replace(/\/+$/, "") : `/${rawPath.replace(/\/+$/, "")}`;
  const formattedHost = host.includes(":") && !host.startsWith("[") ? `[${host}]` : host;
  const portSegment = port ? `:${port}` : "";
  return `${parts.protocol}://${formattedHost}${portSegment}${pathPrefix}`;
}

export function normalizeBaseUrl(raw: string): string {
  const trimmed = raw.trim().replace(/\/+$/, "");
  if (!trimmed) return "";
  try {
    const parsed = new URL(trimmed);
    if (parsed.protocol !== "http:" && parsed.protocol !== "https:") {
      return "";
    }
    return parsed.toString().replace(/\/+$/, "");
  } catch {
    return "";
  }
}

export function isMixedContentBlocked(baseUrl: string): boolean {
  return (
    typeof window !== "undefined" &&
    window.location.protocol === "https:" &&
    baseUrl.toLowerCase().startsWith("http://")
  );
}

function classifyFetchError(
  error: unknown,
  baseUrl: string,
  serverName: string,
): { message: string; diagnostic: ConnectionDiagnostic } {
  if (isMixedContentBlocked(baseUrl)) {
    return {
      diagnostic: "mixed-content",
      message: `Mixed-content block: this HTTPS page cannot call plain http:// LAN endpoints like ${baseUrl}. Run ORBIT locally over HTTP on your home network or place an HTTPS proxy in front of ${serverName}.`,
    };
  }
  if (error instanceof DOMException && error.name === "AbortError") {
    return {
      diagnostic: "timeout",
      message: `Timed out reaching ${serverName} at ${baseUrl}. Verify the device is awake on the same Wi-Fi or hotspot.`,
    };
  }
  if (error instanceof TypeError) {
    return {
      diagnostic: "cors-or-network",
      message: `Network or CORS error contacting ${baseUrl}. Confirm ${serverName} is running, reachable on your LAN, and sends Access-Control-Allow-Origin headers for this browser origin.`,
    };
  }
  return {
    diagnostic: "http-error",
    message: error instanceof Error ? error.message : `Failed to reach ${serverName}.`,
  };
}

function buildAuthHeaders(useAuth: boolean, token?: string): Record<string, string> {
  const headers: Record<string, string> = {
    "Content-Type": "application/json",
  };
  if (useAuth && token && token.trim()) {
    headers.Authorization = `Bearer ${token.trim()}`;
  }
  return headers;
}

function extractModelIds(payload: unknown): string[] {
  if (!payload || typeof payload !== "object") return [];
  const obj = payload as {
    data?: Array<{ id?: unknown; name?: unknown }>;
    models?: Array<{ id?: unknown; name?: unknown; model?: unknown }>;
  };

  const ids: string[] = [];
  if (Array.isArray(obj.data)) {
    for (const entry of obj.data) {
      if (entry && typeof entry.id === "string" && entry.id.trim()) {
        ids.push(entry.id.trim());
      } else if (entry && typeof entry.name === "string" && entry.name.trim()) {
        ids.push(entry.name.trim());
      }
    }
  }
  if (Array.isArray(obj.models)) {
    for (const entry of obj.models) {
      const candidate =
        typeof entry?.id === "string"
          ? entry.id
          : typeof entry?.model === "string"
            ? entry.model
            : typeof entry?.name === "string"
              ? entry.name
              : "";
      if (candidate.trim()) ids.push(candidate.trim());
    }
  }
  return Array.from(new Set(ids));
}

export interface OpenAICompatibleAdapterOptions {
  id: AIProviderId;
  label: string;
  shortLabel: string;
  description: string;
  resolveConfig: (settings: OrbitSettings) => OpenAICompatibleConfig;
  getDisplayName?: (settings: OrbitSettings) => string;
}

/**
 * Reusable factory for any OpenAI-compatible LAN inference server.
 * Use this to register future backends (such as a PS5-hosted inference server)
 * without changing any UI components.
 */
export function createOpenAICompatibleProvider(options: OpenAICompatibleAdapterOptions): AIProvider {
  return {
    id: options.id,
    label: options.label,
    shortLabel: options.shortLabel,
    description: options.description,
    isLocal: true,
    requiresServer: true,

    async checkConnection(
      settings: OrbitSettings,
      ephemeralLocalToken?: string,
    ): Promise<ConnectionStatus> {
      const cfg = options.resolveConfig(settings);
      const serverName = options.getDisplayName?.(settings) ?? "local server";
      const baseUrl = normalizeBaseUrl(cfg.baseUrl || buildOpenAIEndpointUrl(cfg));

      if (!baseUrl) {
        return {
          state: "disconnected",
          label: "Disconnected",
          detail: "Enter a valid LAN IP / hostname, port, and http:// or https:// protocol.",
          diagnostic: "invalid-url",
          checkedAt: Date.now(),
        };
      }

      if (isMixedContentBlocked(baseUrl)) {
        return {
          state: "disconnected",
          label: "Disconnected",
          detail: `Mixed-content block: browsers on HTTPS cannot call plain http:// LAN endpoints (${baseUrl}). Run ORBIT locally over HTTP or configure HTTPS on ${serverName}.`,
          diagnostic: "mixed-content",
          endpointUrl: baseUrl,
          checkedAt: Date.now(),
        };
      }

      const controller = new AbortController();
      const timer = window.setTimeout(() => controller.abort(), 5000);
      const startedAt = Date.now();

      try {
        const response = await fetch(`${baseUrl}/models`, {
          method: "GET",
          headers: buildAuthHeaders(cfg.requireToken, ephemeralLocalToken),
          signal: controller.signal,
        });

        const latencyMs = Date.now() - startedAt;

        if (response.status === 401 || response.status === 403) {
          return {
            state: "auth_failed",
            label: "Authentication failed",
            detail: cfg.requireToken
              ? `${serverName} rejected the Bearer API key (HTTP ${response.status}). Check your session token.`
              : `${serverName} requires an API key (HTTP ${response.status}). Enable optional API-key authentication in Settings.`,
            diagnostic: "auth",
            endpointUrl: baseUrl,
            httpStatus: response.status,
            latencyMs,
            checkedAt: Date.now(),
          };
        }

        if (!response.ok) {
          return {
            state: "disconnected",
            label: "Disconnected",
            detail: `${serverName} responded with HTTP ${response.status} on /models. Verify the endpoint path (typically /v1).`,
            diagnostic: "http-error",
            endpointUrl: baseUrl,
            httpStatus: response.status,
            latencyMs,
            checkedAt: Date.now(),
          };
        }

        const payload = await response.json().catch(() => null);
        const models = extractModelIds(payload);
        const configuredModel = cfg.model.trim();

        if (models.length === 0) {
          return {
            state: "model_unavailable",
            label: "Model unavailable",
            detail: `${serverName} answered /models, but no loaded model IDs were returned. Load a model on the server first.`,
            diagnostic: "model-missing",
            endpointUrl: baseUrl,
            httpStatus: response.status,
            latencyMs,
            models: [],
            checkedAt: Date.now(),
          };
        }

        if (
          configuredModel &&
          configuredModel !== "local-model" &&
          !models.includes(configuredModel)
        ) {
          return {
            state: "model_unavailable",
            label: "Model unavailable",
            detail: `Configured model "${configuredModel}" is not loaded on ${serverName}. Select one of the available model IDs below.`,
            diagnostic: "model-missing",
            endpointUrl: baseUrl,
            httpStatus: response.status,
            latencyMs,
            models,
            checkedAt: Date.now(),
          };
        }

        const activeModel = configuredModel && models.includes(configuredModel)
          ? configuredModel
          : models[0];

        return {
          state: "connected",
          label: "Connected",
          detail: `Verified /models on ${serverName}. Active model: ${activeModel}`,
          diagnostic: "none",
          endpointUrl: baseUrl,
          httpStatus: response.status,
          latencyMs,
          models,
          checkedAt: Date.now(),
        };
      } catch (error) {
        const info = classifyFetchError(error, baseUrl, serverName);
        return {
          state: "disconnected",
          label: "Disconnected",
          detail: info.message,
          diagnostic: info.diagnostic,
          endpointUrl: baseUrl,
          checkedAt: Date.now(),
        };
      } finally {
        window.clearTimeout(timer);
      }
    },

    async sendMessage(request: ProviderChatRequest): Promise<ProviderChatResponse> {
      const { settings, messages, systemInstruction, ephemeralLocalToken, onToken, signal } = request;
      const cfg = options.resolveConfig(settings);
      const serverName = options.getDisplayName?.(settings) ?? "local server";
      const baseUrl = normalizeBaseUrl(cfg.baseUrl || buildOpenAIEndpointUrl(cfg));

      if (!baseUrl) {
        throw new LocalProviderError("Invalid OpenAI-compatible endpoint URL. Check host and port in Settings.", {
          connectionState: "disconnected",
          diagnostic: "invalid-url",
        });
      }

      if (isMixedContentBlocked(baseUrl)) {
        throw new LocalProviderError(
          `Mixed-content block: HTTPS browser origin cannot reach ${baseUrl}. Run ORBIT over local HTTP or use an HTTPS proxy.`,
          {
            connectionState: "disconnected",
            diagnostic: "mixed-content",
          },
        );
      }

      const model = cfg.model.trim() || "local-model";
      const useStreaming = cfg.useStreaming;
      const startedAt = Date.now();

      const payloadMessages = [
        ...(systemInstruction ? [{ role: "system", content: systemInstruction }] : []),
        ...messages.map((m) => ({ role: m.role, content: m.content })),
      ];

      try {
        const response = await fetch(`${baseUrl}/chat/completions`, {
          method: "POST",
          headers: buildAuthHeaders(cfg.requireToken, ephemeralLocalToken),
          body: JSON.stringify({
            model,
            messages: payloadMessages,
            temperature: cfg.temperature,
            max_tokens: cfg.maxTokens,
            stream: useStreaming,
          }),
          signal,
        });

        if (response.status === 401 || response.status === 403) {
          throw new LocalProviderError(
            `${serverName} rejected authentication (HTTP ${response.status}). Check your optional API key in Settings.`,
            {
              connectionState: "auth_failed",
              diagnostic: "auth",
              httpStatus: response.status,
            },
          );
        }

        if (!response.ok) {
          const errBody = await response.text().catch(() => "");
          const lowered = errBody.toLowerCase();
          const isModelIssue =
            response.status === 404 ||
            lowered.includes("model") && (lowered.includes("not found") || lowered.includes("unavailable") || lowered.includes("not loaded"));

          throw new LocalProviderError(
            isModelIssue
              ? `Model "${model}" is unavailable on ${serverName} (HTTP ${response.status}). Run Test /v1/models in Settings.`
              : `${serverName} returned HTTP ${response.status}${errBody ? `: ${errBody.slice(0, 140)}` : ""}`,
            {
              connectionState: isModelIssue ? "model_unavailable" : "disconnected",
              diagnostic: isModelIssue ? "model-missing" : "http-error",
              httpStatus: response.status,
            },
          );
        }

        if (useStreaming && response.body) {
          const reader = response.body.getReader();
          const decoder = new TextDecoder("utf-8");
          let buffer = "";
          let accumulated = "";

          while (true) {
            const { done, value } = await reader.read();
            if (done) break;
            buffer += decoder.decode(value, { stream: true });

            const lines = buffer.split("\n");
            buffer = lines.pop() ?? "";

            for (const rawLine of lines) {
              const line = rawLine.trim();
              if (!line || !line.startsWith("data:")) continue;
              const dataStr = line.slice(5).trim();
              if (dataStr === "[DONE]") continue;
              try {
                const chunk = JSON.parse(dataStr) as {
                  choices?: Array<{ delta?: { content?: string }; text?: string }>;
                };
                const delta = chunk.choices?.[0]?.delta?.content ?? chunk.choices?.[0]?.text ?? "";
                if (delta) {
                  accumulated += delta;
                  onToken?.(accumulated);
                }
              } catch {
                // Ignore malformed partial SSE frames from local servers
              }
            }
          }

          if (!accumulated.trim()) {
            throw new LocalProviderError(
              `${serverName} closed the stream without returning text.`,
              {
                connectionState: "model_unavailable",
                diagnostic: "model-missing",
              },
            );
          }

          return {
            text: accumulated.trim(),
            provider: options.id,
            model,
            latencyMs: Date.now() - startedAt,
          };
        }

        const data = (await response.json()) as {
          choices?: Array<{ message?: { content?: string }; text?: string }>;
          model?: string;
        };

        const content = data.choices?.[0]?.message?.content ?? data.choices?.[0]?.text ?? "";
        if (!content.trim()) {
          throw new LocalProviderError(
            `${serverName} returned an empty response.`,
            {
              connectionState: "model_unavailable",
              diagnostic: "model-missing",
            },
          );
        }

        onToken?.(content.trim());
        return {
          text: content.trim(),
          provider: options.id,
          model: data.model ?? model,
          latencyMs: Date.now() - startedAt,
        };
      } catch (error) {
        if (error instanceof LocalProviderError) {
          throw error;
        }
        const info = classifyFetchError(error, baseUrl, serverName);
        throw new LocalProviderError(info.message, {
          connectionState: "disconnected",
          diagnostic: info.diagnostic,
        });
      }
    },
  };
}

export const openAICompatibleProvider: AIProvider = createOpenAICompatibleProvider({
  id: "openai-compatible",
  label: "OpenAI-Compatible Local",
  shortLabel: "PocketPal / LAN",
  description:
    "Connects directly from your browser to PocketPal (OnePlus LAN), Ollama, LM Studio, llama.cpp, or any /v1/chat/completions server.",
  resolveConfig: (settings) => settings.openAICompatible,
  getDisplayName: (settings) =>
    settings.openAICompatible.presetId === "pocketpal"
      ? "PocketPal"
      : settings.openAICompatible.presetId === "ollama"
        ? "Ollama"
        : settings.openAICompatible.presetId === "lmstudio"
          ? "LM Studio"
          : settings.openAICompatible.presetId === "llamacpp"
            ? "llama.cpp"
            : "Local API server",
});
