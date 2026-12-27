import type {
  AIProviderId,
  ChatMessage,
  ConnectionStatus,
  GameProfile,
  MemoryItem,
  OrbitSettings,
} from "../../types/orbit";

export interface ProviderChatRequest {
  messages: Pick<ChatMessage, "role" | "content">[];
  systemInstruction: string;
  settings: OrbitSettings;
  memories: MemoryItem[];
  activeGame: GameProfile | null;
  // Optional ephemeral token for local OpenAI-compatible servers (memory only)
  ephemeralLocalToken?: string;
  signal?: AbortSignal;
  onToken?: (accumulatedText: string) => void;
}

export interface ProviderChatResponse {
  text: string;
  provider: AIProviderId;
  model: string;
  latencyMs: number;
}

export interface AIProvider {
  id: AIProviderId;
  label: string;
  shortLabel: string;
  description: string;
  isLocal: boolean;
  requiresServer: boolean;
  checkConnection: (settings: OrbitSettings, ephemeralLocalToken?: string) => Promise<ConnectionStatus>;
  sendMessage: (request: ProviderChatRequest) => Promise<ProviderChatResponse>;
}
