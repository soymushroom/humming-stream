// PROTOTYPE (throwaway): tiny WebSocket client for the prototype host (default port 18765).
// Never point this at the production host (8765).
import { WebSocket } from "ws";

export function connect(port = 18765) {
  if (port === 8765) throw new Error("refusing to talk to the production host");
  const socket = new WebSocket(`ws://127.0.0.1:${port}`);
  const ready = new Promise((resolve, reject) => {
    socket.once("open", resolve);
    socket.once("error", reject);
  });
  return {
    ready,
    call: (command) =>
      new Promise((resolve) => {
        socket.once("message", (data) => resolve(JSON.parse(data.toString())));
        socket.send(JSON.stringify(command));
      }),
    close: () => socket.close(),
  };
}
