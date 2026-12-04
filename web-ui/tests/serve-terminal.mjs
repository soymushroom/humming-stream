// Test-only terminal input for the real serve CLI, restricted to its own process.
import { existsSync } from "node:fs";
import path from "node:path";

if (
  process.env.HUMMING_TEST_STOP_MARKER &&
  process.argv[1]?.endsWith(path.join("scripts", "serve.mjs"))
) {
  Object.defineProperty(process.stdin, "isTTY", { value: true });
  const timer = setInterval(() => {
    if (!existsSync(process.env.HUMMING_TEST_STOP_MARKER)) return;
    clearInterval(timer);
    process.emit("SIGINT");
    setTimeout(() => {
      process.stdin.push("y\n");
      setTimeout(() => {
        process.stdin.pause();
        process.stdin.unref?.();
      }, 500);
    }, 100);
  }, 50);
  timer.unref();
}
