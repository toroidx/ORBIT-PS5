import { Fragment, type ReactNode } from "react";

interface MessageTextProps {
  text: string;
  className?: string;
}

function renderInline(line: string, keyPrefix: string): ReactNode[] {
  // Safe inline parser for **bold**, *italic*, and `code` — zero raw HTML injection
  const pattern = /(\*\*[^*]+\*\*|`[^`]+`|\*[^*]+\*)/g;
  const parts = line.split(pattern);

  return parts.map((part, idx) => {
    const key = `${keyPrefix}-${idx}`;
    if (part.startsWith("**") && part.endsWith("**") && part.length > 4) {
      return (
        <strong key={key} className="font-semibold text-slate-100">
          {part.slice(2, -2)}
        </strong>
      );
    }
    if (part.startsWith("`") && part.endsWith("`") && part.length > 2) {
      return (
        <code
          key={key}
          className="rounded bg-slate-800/90 px-1.5 py-0.5 font-mono text-[0.86em] text-cyan-200"
        >
          {part.slice(1, -1)}
        </code>
      );
    }
    if (part.startsWith("*") && part.endsWith("*") && part.length > 2) {
      return (
        <em key={key} className="italic text-slate-200">
          {part.slice(1, -1)}
        </em>
      );
    }
    return <Fragment key={key}>{part}</Fragment>;
  });
}

export function MessageText({ text, className = "" }: MessageTextProps) {
  const blocks = text.split(/(```[\s\S]*?```)/g);

  return (
    <div className={`space-y-2 leading-relaxed ${className}`}>
      {blocks.map((block, blockIdx) => {
        if (block.startsWith("```") && block.endsWith("```")) {
          const inner = block.slice(3, -3).replace(/^[a-zA-Z0-9_-]+\n/, "");
          return (
            <pre
              key={`code-${blockIdx}`}
              className="overflow-x-auto rounded-xl border border-white/10 bg-[#090d14] p-3 font-mono text-xs text-slate-200"
            >
              <code>{inner}</code>
            </pre>
          );
        }

        const lines = block.split("\n");
        const elements: ReactNode[] = [];
        let listBuffer: string[] = [];

        const flushList = (flushKey: string) => {
          if (listBuffer.length === 0) return;
          elements.push(
            <ul key={flushKey} className="space-y-1 pl-4 text-slate-200/95">
              {listBuffer.map((item, idx) => (
                <li key={`${flushKey}-${idx}`} className="list-disc marker:text-cyan-400/70">
                  {renderInline(item, `${flushKey}-${idx}`)}
                </li>
              ))}
            </ul>,
          );
          listBuffer = [];
        };

        lines.forEach((rawLine, lineIdx) => {
          const trimmed = rawLine.trim();
          if (!trimmed) {
            flushList(`list-${blockIdx}-${lineIdx}`);
            return;
          }
          if (trimmed.startsWith("- ") || trimmed.startsWith("* ")) {
            listBuffer.push(trimmed.slice(2));
            return;
          }
          flushList(`list-${blockIdx}-${lineIdx}`);
          elements.push(
            <p key={`p-${blockIdx}-${lineIdx}`} className="text-pretty">
              {renderInline(trimmed, `p-${blockIdx}-${lineIdx}`)}
            </p>,
          );
        });

        flushList(`list-end-${blockIdx}`);
        return <Fragment key={`blk-${blockIdx}`}>{elements}</Fragment>;
      })}
    </div>
  );
}
