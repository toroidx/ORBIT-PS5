import "dotenv/config";
import express from "express";
import fs from "fs";
import path from "path";
import { fileURLToPath } from "url";
import { GoogleGenAI } from "@google/genai";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);

const PORT = Number(process.env.PORT) || 3000;
const GEMINI_MODEL = "gemini-helium";
const MAX_MESSAGES = 40;
const MAX_CONTENT_CHARS = 8000;
const MAX_SYSTEM_CHARS = 6000;

interface IncomingMessage {
  role: "user" | "assistant";
  content: string;
}

function getGeminiClient(): GoogleGenAI | null {
  const apiKey = process.env.GEMINI_API_KEY?.trim();
  if (!apiKey || apiKey === "MY_GEMINI_API_KEY") {
    return null;
  }
  return new GoogleGenAI({
    apiKey,
    httpOptions: { headers: { "User-Agent": "aistudio-build" } },
  });
}

function validateMessages(raw: unknown): IncomingMessage[] | null {
  if (!Array.isArray(raw) || raw.length === 0 || raw.length > MAX_MESSAGES) {
    return null;
  }
  const normalized: IncomingMessage[] = [];
  for (const item of raw) {
    if (!item || typeof item !== "object") return null;
    const candidate = item as Record<string, unknown>;
    if (candidate.role !== "user" && candidate.role !== "assistant") return null;
    if (typeof candidate.content !== "string") return null;
    const trimmed = candidate.content.trim();
    if (!trimmed) continue;
    normalized.push({
      role: candidate.role,
      content: trimmed.slice(0, MAX_CONTENT_CHARS),
    });
  }
  return normalized.length > 0 ? normalized : null;
}

async function startServer() {
  const app = express();
  app.disable("x-powered-by");
  app.use(express.json({ limit: "256kb" }));

  // Minimal health check
  app.get("/api/health", (_req, res) => {
    res.json({ status: "ok", timestamp: new Date().toISOString() });
  });

  // Safe capability check — never returns any key or secret value
  app.get("/api/gemini/status", (_req, res) => {
    const apiKey = process.env.GEMINI_API_KEY?.trim();
    const configured = Boolean(apiKey && apiKey !== "MY_GEMINI_API_KEY");
    res.json({
      configured,
      model: GEMINI_MODEL,
    });
  });

  // Optional server-side Gemini proxy provider
  app.post("/api/chat", async (req, res) => {
    const ai = getGeminiClient();
    if (!ai) {
      res.status(503).json({
        error:
          "Server-side Gemini proxy is not configured. Check GEMINI_API_KEY in Settings > Secrets, or switch ORBIT to the Offline Engine or a local OpenAI-compatible endpoint.",
      });
      return;
    }

    const body = req.body as Record<string, unknown> | undefined;
    const messages = validateMessages(body?.messages);
    if (!messages) {
      res.status(400).json({ error: "Invalid messages payload." });
      return;
    }

    const rawSystem = typeof body?.systemInstruction === "string" ? body.systemInstruction : "";
    const systemInstruction = rawSystem.trim().slice(0, MAX_SYSTEM_CHARS) || undefined;

    const requestedModel =
      typeof body?.model === "string" && body.model.trim() ? body.model.trim() : GEMINI_MODEL;
    const allowedModels = new Set(["gemini-helium", "gemini-3.5-flash-lite"]);
    const model = allowedModels.has(requestedModel) ? requestedModel : GEMINI_MODEL;

    // Build stateless turn replay for Interactions API
    const input =
      messages.length === 1 && messages[0].role === "user"
        ? messages[0].content
        : messages.map((msg) =>
            msg.role === "user"
              ? {
                  type: "user_input" as const,
                  content: [{ type: "text" as const, text: msg.content }],
                }
              : {
                  type: "model_output" as const,
                  content: [{ type: "text" as const, text: msg.content }],
                },
          );

    try {
      const startedAt = Date.now();
      const interaction = await ai.interactions.create({
        model,
        input,
        system_instruction: systemInstruction,
        generation_config: { thinking_level: "low" },
        store: false,
      });

      const text = interaction.output_text?.trim();
      if (!text) {
        res.status(502).json({ error: "The upstream model returned an empty response." });
        return;
      }

      res.json({
        text,
        model,
        provider: "gemini-proxy",
        latencyMs: Date.now() - startedAt,
      });
    } catch (error) {
      const errObj = error as { status?: number; message?: string };
      const status = typeof errObj?.status === "number" && errObj.status >= 400 && errObj.status < 600
        ? errObj.status
        : 502;
      const safeMessage =
        status === 401 || status === 403
          ? "Gemini API authentication failed. Verify your API key in Settings > Secrets."
          : status === 429
            ? "Rate limit or quota reached on the server-side Gemini proxy. Try again shortly or switch to your local endpoint."
            : "Unable to complete request through the server-side Gemini proxy.";

      res.status(status).json({ error: safeMessage });
    }
  });

  // Return 404 JSON for unknown /api routes
  app.use("/api", (_req, res) => {
    res.status(404).json({ error: "API route not found." });
  });

  const isProd = process.env.NODE_ENV === "production";
  const distDir = path.resolve(__dirname, "dist");

  if (!isProd) {
    const { createServer: createViteServer } = await import("vite");
    const vite = await createViteServer({
      server: { middlewareMode: true },
      appType: "spa",
    });
    app.use(vite.middlewares);
  } else if (fs.existsSync(distDir)) {
    app.use(express.static(distDir));
    app.get("*", (_req, res) => {
      res.sendFile(path.join(distDir, "index.html"));
    });
  }

  app.listen(PORT, "0.0.0.0", () => {
    console.log(`ORBIT server listening on http://localhost:${PORT}`);
  });
}

startServer().catch((err) => {
  console.error("Failed to start ORBIT server:", err);
  process.exit(1);
});
