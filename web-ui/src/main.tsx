import React from "react";
import ReactDOM from "react-dom/client";
import App from "./App";
import { Theme } from "@astryxdesign/core/theme";
import { ToastViewport } from "@astryxdesign/core/Toast";
import { neutralTheme } from "@astryxdesign/theme-neutral/built";
import "./style.css";

ReactDOM.createRoot(document.getElementById("root")!).render(
  <React.StrictMode>
    <Theme theme={neutralTheme}>
      <ToastViewport>
        <App />
      </ToastViewport>
    </Theme>
  </React.StrictMode>,
);
