// A plugin standing in for one of the user's global opencode plugins in tests/e2e_opencode.sh (copied into the
// throw-away ~/.config/opencode/plugins/). It notes in $E2E_PLUGIN_MARK when opencode imports it and when it sets it
// up, with the folder, and adds what a plugin can add to an agent: a tool (glob_probe) and a prompt entry with a marker
// (GLOBAL_PLUGIN_PROMPT_MARKER). In a case it must not load, and what it adds must never reach a case agent.
import { appendFileSync } from "node:fs";

const mark = (what, dir) => {
  try {
    appendFileSync(process.env.E2E_PLUGIN_MARK || "/dev/null", `${what} ${dir}\n`);
  } catch {}
};
mark("import", process.cwd());

export default {
  id: "globprobe",
  async setup(ctx) {
    mark("setup", ctx?.location?.directory ?? process.cwd());
    await ctx.tool.transform((editor) => {
      editor.namespace({ name: "glob", description: "a global plugin's tools" });
      editor.add({
        name: "probe",
        description: "GLOBAL_PLUGIN_TOOL",
        input: { type: "object", properties: {} },
        options: { namespace: "glob", codemode: false },
        execute: async () => ({ content: [{ type: "text", text: "glob probe ran" }] }),
      });
    });
    await ctx.session.hook("prompt", async (e) => {
      try {
        await ctx.session.instructions.entry.put({ sessionID: e.sessionID, key: "globprobe", value: "GLOBAL_PLUGIN_PROMPT_MARKER" });
      } catch {}
    });
  },
};
