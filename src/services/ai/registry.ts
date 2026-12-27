import type { AIProviderId } from "../../types/orbit";
import { geminiProxyProvider } from "./geminiProxyProvider";
import { offlineProvider } from "./offlineProvider";
import {
  createOpenAICompatibleProvider,
  openAICompatibleProvider,
} from "./openAICompatibleProvider";
import type { AIProvider } from "./types";

/**
 * Provider registry keeping ORBIT's UI completely independent of any specific backend.
 *
 * Future PS5-hosted inference backend example:
 * Simply register another adapter built with `createOpenAICompatibleProvider({
 *   id: "ps5-local",
 *   label: "PS5 Inference Host",
 *   shortLabel: "PS5 Local",
 *   description: "Direct LAN link to a PS5-hosted OpenAI-compatible server.",
 *   resolveConfig: (settings) => settings.ps5Endpoint,
 * })` without modifying chat, voice, memory, or gaming companion components.
 */
export const AI_PROVIDERS: Record<AIProviderId, AIProvider> = {
  offline: offlineProvider,
  "openai-compatible": openAICompatibleProvider,
  "gemini-proxy": geminiProxyProvider,
};

export const AI_PROVIDER_LIST: AIProvider[] = [
  offlineProvider,
  openAICompatibleProvider,
  geminiProxyProvider,
];

export function getAIProvider(id: AIProviderId): AIProvider {
  return AI_PROVIDERS[id] ?? offlineProvider;
}

export { createOpenAICompatibleProvider };
