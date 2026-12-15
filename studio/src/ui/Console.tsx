export function Console({ text }: { text: string }) {
  if (!text) return null;
  return (
    <details className="console">
      <summary>Console</summary>
      <pre className="log">{text}</pre>
    </details>
  );
}
