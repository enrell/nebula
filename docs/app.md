# The desktop app

`app/` is nebula's window: a desktop app (Tauri 2) for running an investigation with several agents, on
[opencode](https://opencode.ai), [Claude Code](#agents-on-claude) or [Antigravity](#agents-on-antigravity). They do the
agents' work. nebula starts or
attaches to an opencode server for each open workspace and adds the parts it lacks: what each agent is doing, the case's source of truth, the requests, the tests,
playbooks, and a review of what changed. The forensic layer (`nebula-fx`, [forensics.md](forensics.md)) is a
C++ engine. `nebula mcp`, `nebula fx ...` and the other forensic subcommands run it from the app's binary.

## The window

Three columns: the navigation on the left, the agent in the middle, and a panel of tools on the right. The two sides are
made wider or narrower by their edge (a double click gives the usual width back) and closed or opened with their button
or a key: `Ctrl+Shift+\` the navigation, `Ctrl+\` the tools. The window remembers both.

- **Navigation**: the [kind of work](#kinds-of-work), search (`Ctrl+K`), **New agent**, **Automations**, **Code
  Review**, then the folders of that kind: the
  open ones with their agents (each with its state on the right: *now*, how long ago, *Needs you*, *Asked you*; hover
  for the opening of its last answer, its playbook's progress and its `Alt` key), and the ones you opened before. At the bottom, the
  opencode server (with **Try again** when it did not start), settings and the palette.
- **Several workspaces open at once**: opening a folder leaves the others open, with their agents at work. One is in
  view; a click on another, or on one of its agents, brings it into view as it was. The agents waiting for you are
  counted, announced and reached with `Ctrl+J` across all of them. The `x` beside a workspace's name closes it: its
  agents and its opencode stop, their conversations stay.
- **Home** (`Ctrl+N`): *What should we work on?* Type the task and an agent opens with it as its first message and
  goal, with every skill at hand; it is named after it. The machine (this one, or a host over SSH) and the folder are
  picked under the box. `Ctrl+Shift+N` opens an agent with a name, goal, model and skills set up front.
- **The agent**: the folder and the agent's name, its state, and a menu (goal, rename, reload, copy the
  session ID, the working directory or the conversation as Markdown, archive, tokens and cost). The session streams
  reasoning, tool calls and text. The composer names the agent the message goes to; `+` loads a skill or attaches
  another agent's context or the Case, and the model is picked beside the send button.
- **As it is written**: an answer flows at an even pace, however its model sends it, and is Markdown from its first
  word. The end of the conversation stays in view, unless you scroll up: then it stays where you read, and a button
  takes you back (**New activity** when something came meanwhile). Point at an answer to copy it as Markdown, and at a
  block of code to copy just that.
- **Resume a session**: the sessions of opencode, Claude Code and Antigravity that are not agents yet, the ones started
  in their own window or terminal included, are listed under the task box on the home screen and in **Resume a session** (command palette):
  this folder's, or every folder's, searched by title. Resumed, a session becomes an agent with its whole
  conversation. One in another folder is resumed there, or, for opencode's, moved here (**Move here**).
- **Move to another folder** (the menu of an agent on opencode): the agent's session moves to the folder you choose (opencode's
  `move`), and that folder becomes the workspace, with the agent in it. From then on its files, tools and
  `AGENTS.md` are that folder's; other folders it reaches through the shell. The conversation shows the move. An
  agent that is working is moved once it stops; its subagents and side chat stay where they were.
- **The composer**: `/` at the start of a message lists opencode's commands (its own, `~/.config/opencode` and the
  folder's `.opencode/commands`) and runs the one picked; `@` lists the workspace's files and the other agents: a file
  goes with the message as an attachment tied to the words that name it, an agent as its context. Images and files
  from this machine are pasted (`Ctrl+V`), dropped on the box or attached from `+`, up to 20 MB each; an image sent to
  a model that says it does not read images is stopped with a warning. One too large to go in one piece is made smaller.
  Beside the model, the **effort** picks one of
  that model's variants (low, high, max…), for models that have them. `↑` in an empty box brings back what you sent
  before.
- **Go back to before a message**: point at a message you sent and press the arrow at its corner. The conversation goes
  back to what it was before it, the files that conversation changed since go back too, and your words return to the box
  to be said another way: the agent no longer knows what was undone. When files change, a box lists them first and
  offers **Conversation only**. A file somebody else may have changed too (you, another agent, a program) is listed
  apart and stays unless you tick it. An agent at work stops first. **Undo**, above the box, brings everything back
  until the next message.
  - What does not go back: files git ignores, dependencies and build folders, commits, what a command did outside the
    folder, and the Case. A file too large to keep is named and left as it is.
  - It works on the three engines. In Claude Code the conversation goes on in a copy and the first one is left as it
    was; Antigravity has no way back of its own, so a new conversation of it starts, told what was said until there.
  - The agents of the board go back through their task instead.
- **Images of a message** show as small squares, in the box and in the conversation. A click opens one over the window.
  One not sent yet can be marked there (`A` arrow, `B` box, `D` draw, `T` text, in four colors), have a part hidden
  (`H`: painted over in what is sent, not blurred), be cropped (`C`) and have a **comment** of its own, which the agent
  reads as being about that image. `Ctrl+Z` undoes each step and **Original** all of them, also after closing it. One
  already sent is opened to look at, or to **Mark and send again**.
- **Context**: the ring in the composer is how much of the model's context the conversation uses. It opens to what
  fills it (system prompt, tools, skills, messages…) and to **Compact**, which replaces the conversation so far with a
  summary of it.
- **Questions**: an agent that asks something with options shows them above the composer: `1`…`9` or a click picks one,
  or you write your own answer.
- **In the background**: what an agent left running (a shell command, mostly) shows above its composer with how long
  it has run, its output as it comes and **Stop**; the finished ones stay folded below. The navigation marks an agent
  with work running in the background. nebula checks with opencode every 15 seconds that it still runs, since opencode keeps a
  command as running for ever when it ends with it: such a command reads "ended with its opencode". Stop says what
  happened: stopped, or already ended. A command another opencode runs (yours, in a terminal, on a session you resumed
  here) is marked "in another opencode"; on Linux, Stop ends it too. These commands end with their opencode, so an
  agent that has one running cannot move to another folder until it ends.
- **Move to background**: when an agent waits for a command (or a subagent) for more than two seconds, a hint shows
  beside it. `Ctrl+B` (or the palette) lets it keep running among the background work while the agent goes on with the
  rest; the agent is told when it ends. It works for opencode and Claude, and with
  several at once all of them move; Antigravity has no way to ask for it. In a terminal, `Ctrl+B` stays with the shell.
- **Subagents**: when an agent launches subagents, each shows in the session as a row with its state and how long it
  took, and *Received result for …* when its answer comes back. A row opens the subagent's own conversation, with a
  path back to its agent and a menu to copy its session ID, directory or conversation, reload or stop it.

- **A small window**, or one zoomed in: the agent and the panel share what there is, and under 820 pixels they take turns,
  the agent first. The button at the end of the agent's header shows the tools whenever they are hidden.
- What you started stays while you look at something else: messages not sent yet, answers half chosen, a task's changes,
  a terminal and what it printed.

## Kinds of work

The switch at the top of the navigation (`Ctrl+Shift+1` to `4`) sets what the window is for. Each open folder belongs to
one kind, and keeps it; the agents of the others go on, and a dot on a kind's icon says that one works there or waits
for you.

| | Lists | Its agents | Its tools |
|---|---|---|---|
| **Code** | Projects | Follow the project's own instructions and run its checks before saying something works | Overview, Review, Files, Terminal, Browser, Subagents, Side chat, Pull requests |
| **Investigation** | Investigations | Keep the Case: credentials, protections, routes, requests, hypotheses, measurements | Those, and Case, Requests, Tests |
| **General** | Conversations | Study, research with sources, write and make things; no folder to choose: they share one of nebula's own (`~/.local/share/nebula/general`, `%LOCALAPPDATA%\nebula\general` on Windows) | Gallery, Files, Browser, Side chat, Subagents, Terminal |
| **Games** | Games | Keep the game running at every step, and ask before generating anything paid | Overview, Gallery, Files, Terminal, Review |

A folder takes the kind it is first opened in. One opened before there were kinds, or that keeps a Case, is an
investigation. **Use it for something else** (`…` beside its name, or `Ctrl+K`) moves it with its agents, who are told.
The default model of each kind is in Settings > Models, and a connector says which kinds it is on for. A playbook with
`modes: code, games` in its front matter shows only there; Games has none of its own, so Overview leaves them out until you add one.

In General, **Study**, **Research**, **Write** and **Make an image** under the task box tell the agent how to work before it
starts: small steps with questions, sources beside each claim, a file you can edit, or a generator among its connectors.

## Images, sound and 3D

When an answer names a file of the workspace that is an image, a video, a sound or a 3D model (`.glb`, self-contained
`.gltf`, `.stl`, `.obj`), it shows under the answer, over SSH too: the window reads it through its own connection. A
click opens it large: arrows go to the next one, a model turns with the mouse, *Add to message* sends it back to the
agent. **Gallery** (General and Games) lists everything of the kind in the folder, the newest first. Files, Review and
the board show such files instead of "binary file". One larger than 400 MB, a video the system has no codec for and a
model with Draco or Meshopt compression are not shown. On Linux, sound and video need the GStreamer plugins
(`gst-plugins-base`, `gst-plugins-good` and `gst-libav`); without them nebula says so instead of playing.

## The board

In Code and Games, **Board** (`Ctrl+2`) takes a change from a sentence to a commit: agents plan, implement and review it,
nebula runs the project's checks, and you decide at both ends. It needs a git repository with a first commit.

1. **Draft.** Say what should change. *Plan it* opens a conversation with an agent that reads the code, asks what the
   code does not answer and writes the card: goal, plan, criteria to check one by one, files, risks. Or write the card
   yourself. Everything on it can be edited until it starts.
2. **Approve** it, and it is *Ready*: it starts when there is room (two tasks at once by default). The first time, the
   board shows the checks it found in the project (`package.json`, `Cargo.toml`, `Justfile` and the like) for you to
   confirm or change: they are commands that run on your machine. What you confirmed is kept in nebula's own settings, not in
   the project: checks that arrive changed, with a `git pull` for one, are asked about again before anything runs.
3. **Implementing.** The task gets its own branch (`nebula/<number>-<title>`) and worktree, outside your folder, prepared
   with the setup command and with the files you listed that git leaves out (`.env`). Your checkout is not touched.
4. **Checks.** nebula runs them there, not the agent. Click one to read its output.
5. **Review.** Another agent, in a new conversation that can only read, compares the change with the criteria and gives a
   verdict with findings. A model other than the implementer's sees other things. While it is checked and reviewed the
   implementer takes no messages.
6. What fails goes back to the same implementer with the output or the findings. After three rounds (*Checks and roles*)
   the task is **Blocked** and waits for you.
7. **Your turn.** What was done, the review, the checks and the changes. Say what to change (or point at a hunk) and it
   goes back; or **Merge** (one commit on the base branch, on this machine), **Open a PR** (pushes the branch, with `gh`
   or `glab`) or **Keep the branch**. When the base moved meanwhile, nebula says so and can bring it in and check again;
   conflicts go to the implementer. What is merged is what was checked and reviewed: if the implementer changes something
   after that (you wrote to it in its conversation), the task is checked and reviewed again first.

A check can show what it saw: write `{shots}` in its command for a folder, and the images it leaves there (six at most,
spread evenly, and one sound) show on the task and go to the reviewer, when its model reads images. Such a check fails
when it leaves no image. *Open it with* is a command that runs the task's copy for you to try, from the task or from the
board; it is offered on the machine nebula runs on, not over SSH.

In **Games**, a task is *Code*, *Design* (levels, rules, numbers, texts) or *Art and sound*, each with its own
instructions and, in *Checks and roles*, its own model. A project with a `project.godot` gets a **Playtest** suggested:
Godot runs the game for ten seconds, drawing its frames to `{shots}`, and an error in a script fails it. It needs `godot`
in the PATH and a screen to draw on. *Your turn* has **Play**. For another engine, write commands that do the same.

An **Unreal Engine** project (a folder with a `.uproject`, on the Windows machine that has its engine) is known too:

- **The editor.** The home screen offers to connect it: the connector is the MCP server Epic ships with the engine
  (`http://127.0.0.1:8000/mcp`; `ModelContextProtocol.StartServer` in the editor's console starts it), which Epic calls
  experimental. With the project open there, agents change levels, Blueprints and assets through it, since those files
  are binary. Keep the project in git, with LFS for its assets.
- **The board.** A task works on a copy, and the open editor has the original, so its agents go without that connector:
  they edit C++ and configuration, and change assets with Python scripts the engine runs without a window.
- **Checks.** **Playtest** plays the default map for ten seconds off the screen; an error of a Blueprint fails it. A
  project with C++ gets a **Build**, which needs Visual Studio's C++ tools. `Binaries`, `Intermediate`, `Saved` and
  `DerivedDataCache` stay out of what nebula commits.
- **Merging** stops before it writes anything when the editor holds one of the files: close the project there first.

Nothing is merged, pushed or published without that click. Each role has its own model and effort, from either engine,
for every project in *Checks and roles* or for one task on its card. The agents of a task show in the navigation only
while they work or wait for you, and open from the card. **Stop** ends what a task is doing and **Continue** goes on; a
task that was at work when nebula closed waits for Continue. The board is kept in `<folder>/.nebula/app/board.json`.

## Agents on Claude

An agent can run on Claude Code instead of opencode: pick one of the models under **Claude** for it, when it is created
or as the default. Both kinds work side by side, in the same screens and with the same nebula tools.

- **What it runs**: the `claude` installed on the machine the workspace is on, unmodified, through Anthropic's
  [Agent SDK](https://code.claude.com/docs/en/agent-sdk/overview), with your own sign-in. Your `CLAUDE.md`, skills,
  hooks, MCP servers and permission rules apply. It needs `node` or `bun` there.
- **Signing in** is Claude Code's: when it is signed out, Settings says to run `claude auth login` in a terminal. nebula
  has no sign-in of its own and does not read Claude Code's credentials.
- **Usage** counts toward your plan's limits, shown in Settings. `ANTHROPIC_API_KEY`, `ANTHROPIC_AUTH_TOKEN` and
  `ANTHROPIC_BASE_URL` are taken out of its environment, so it does not bill an API account by surprise. At most two
  Claude agents work at the same time (Settings → Claude); the others wait, and all wait once a limit is reached.
- **What it may do** is picked in the composer: *Ask first*, *Edit files*, *Plan* (it proposes a plan, which you approve
  or send back), *Auto* (Claude Code decides what is safe to do) or *YOLO* (Claude Code's `bypassPermissions`: it never
  asks, anywhere on the machine; chosen while something waits for your permission, it lets that through too). Questions
  and plans still wait for you, and so does a connector set to ask before each use. The board's agents never work in
  YOLO. Permissions it asks for show as any other, one after the other when several come at once.
- **Its thinking** shows as the summary Anthropic gives of it, which comes when that stretch of thinking ends. When there
  is none, only how long it took shows.
- **Its sessions** are Claude Code's, kept by folder: they are listed in **Resume a session** with opencode's, and can
  be resumed in a terminal with `claude --resume`. An agent stays on the engine it started with, and one on Claude does
  not move to another folder.
- **Versions**: nebula is made against one version of Claude Code. With one too old or much newer, Settings says so.

nebula is not made or endorsed by Anthropic. Using it with your own sign-in is one person using Claude Code; to offer it
to other people on their Claude plans, or inside a product, ask Anthropic first
([legal and compliance](https://code.claude.com/docs/en/legal-and-compliance)).

## Agents on Antigravity

Google's Antigravity is the third engine: pick one of the models under **Antigravity**, Gemini's or the others it offers.

- **What it runs**: the Antigravity CLI (`agy`) installed on the machine the workspace is on, unmodified, through
  [`agy acp`](https://antigravity.google/docs/cli/acp), the Agent Client Protocol: the interface Google made for running
  it in other apps' windows, which its [terms](https://antigravity.google/terms) allow. Your own settings, rules and
  skills for it apply.
- **Signing in** is its own: when it is signed out, Settings says to run `agy` in a terminal. nebula has no sign-in for
  it, does not read its credentials and never uses them elsewhere, which the terms forbid.
- **It writes files without asking**, in every mode; version 1.6 does not ask about them through this interface, whatever
  the mode says. It asks before a command and before a connector's tool, and those show as any other permission;
  **Always** lasts for the conversation. So it is not offered for planning or reviewing the board's tasks, and the side
  chat of its agents runs on opencode, or on Claude.
- **What it may do** is picked in the composer: *Ask first*, *Plan* or *Auto* (Antigravity decides which commands are
  safe). A connector that asks before each use is left out of *Auto*, which would not ask.
- **What it does not offer** through this interface: moving a command to the background, its subagents' conversations,
  the plan's limits, and moving an agent to another folder.
- At most two of its agents work at the same time (Settings → General); the others wait.
- Google may use what is said to improve its products, unless you turned that off in Antigravity's own settings.

nebula is not made or endorsed by Google.

## Tools

The panel opens beside the agent (`Ctrl+\`), in tabs; **Open a tool** lists them all with the files, links and pull
requests the session touched. A tool can take the whole window and come back.

| Tool | What it is for |
|---|---|
| **Overview** | What is going on in the conversation, read from it and never asked of a model: the agent's to-do list, each thing you asked with how its answer opens, how long it took and what it changed (a click goes to the message), and, while it works, what it is doing now. Below, the **playbooks**: procedures started with one click and followed step by step (*New investigation*, *Load test*, *Review*, *Deploy*). A playbook that changes production asks first. |
| **Case** (`Ctrl+2`) | The case's source of truth, written by the agents (`nebula_catalog_put`) and editable by you: credentials and session cookies, tokens (JWTs decoded, with their expiry), protections (anti-tamper, pinning, signing), cryptography, routes, hypotheses and measurements. Secrets are masked until you reveal them. Changes since you last looked are marked. |
| **Requests** (`Ctrl+3`) | Every request the agents recorded, in order, with status, latency and where it came from. Filter to the ones not yet analyzed or to the errors. A request opens to its headers and body, and **Compare** puts it beside the same route from another source, with the headers only one side sends marked. |
| **Tests** (`Ctrl+4`) | Hypotheses (open, confirmed, rejected: you decide) and the measurements, drawn as charts. |
| **Review** (`Ctrl+5`) | What each agent changed in the folder, file by file. `J`/`K` move between files, `R` marks one reviewed, and **Ask** sends a question about a hunk to the agent that wrote it. |
| **Subagents** | Every subagent the agent launched, running or done. |
| **Files** (`Ctrl+P`) | The workspace's files: go to a file by typing part of its path, browse the tree, read one, and add it to the message. Only files inside the workspace are read. |
| **Terminal** (`` Ctrl+` ``) | A shell in the workspace, on the machine nebula runs on. It goes on while another tool, screen or workspace is in view, and ends with its tab or its workspace. |
| **Browser** (`Ctrl+Shift+B`) | A page beside the agent. |
| **Side chat** (`Ctrl+Alt+S`) | Another session, on the agent's engine (never Antigravity's, which could not be kept from writing), that is given the agent's context, to ask about its work without adding to its conversation. |
| **Pull requests** | The repository's open pull requests (`gh`) or merge requests (`glab`), with their diff. |

## Pages

- **Automations**: an agent that starts on a schedule (every N minutes, daily or on weekdays at a time) in an
  investigation, with a prompt. Start from a template or write your own; run one now, pause, edit or remove it (with
  undo). They run while that investigation is open, and each run opens an agent. Agents can create one
  with the `nebula_automation` tool. Stored in `automations.json` beside the settings.
- **Code Review**: whether `gh` and `glab` are signed in, the pull requests waiting for your review, their diff, and
  **Review with an agent**, which opens an agent with the pull request as its task.
- **Settings** (`Ctrl+,`):
  - General: opencode (start one or attach to a server); Claude and Antigravity: on or off, the program, how many of its
    agents work at the same time, what new ones may do, and its plan.
  - Appearance: the theme; tool calls detailed or compact (a run of calls folded into one row); accent, background,
    text and message colors (dark theme); the UI, content and code fonts and their sizes, the terminal's size;
    contrast; motion as the system asks, less of it or all of it (with less, nothing slides and answers show as they
    come); diffs unified or side by side, wrapped or not, marked by color, symbols or both; the
    home screen's background (dots, grid, glow, none, or an image of yours).
  - Models: every model of every engine with its context, longest answer, efforts, whether it reads images and its price,
    as its engine reports them; the ones you star come first in every list; the model and effort a new agent starts with.
  - Providers: opencode's providers, connected with a key or the provider's own sign-in. See *Models and keys*.
  - Variables: keys and other values in your environment. See *Models and keys*.
  - Session history: the engines' sessions, this folder's or every folder's, searched by title; resume one as an
    agent, open it in its own folder, archive it in opencode or bring it back.
  - Connectors: MCP servers for the agents (see *Connectors*), and whether opencode, Claude Code, Antigravity, GitHub,
    GitLab and OpenSSH are ready, or what to run.
  - Machines, playbooks, skills, every key, and the version.
- **New investigation** (the `+` beside *Investigations*): a template (Web app and API, Android app, Blocked scraper,
  Load test, Custom), then a name, a place on this machine or the one you are connected to, and what it is about.
  nebula makes the folder, opens it and starts the template's agents with their tasks.

Keys: `Ctrl+K` the command palette, `Ctrl+N` the home screen (`Ctrl+Shift+N` an agent with options), `Ctrl+,` settings,
`Alt+1`…`Alt+8` an agent, `Ctrl+J` the next agent waiting for you, `Ctrl+.` interrupts the current one, `Ctrl+B` moves what it waits for to the background, `Y`/`N` answers
its permission, `/` goes to the composer, `Ctrl +` and `Ctrl −` zoom the window (`Ctrl 0` back to 100%, kept
for next time). They work from anywhere in the window, the terminal included.

## Models and keys

- **A provider** is connected in opencode itself, through its own API: the key or sign-in is kept by opencode, and works
  in every program that uses that opencode. nebula does not keep it.
- **Your own provider** (a server with an OpenAI or Anthropic API, such as LM Studio) goes into opencode's global
  configuration. nebula shows the change first, writes it only if the file is still what you saw, leaves comments and
  everything else as they were, and keeps a copy beside it (`opencode.json.before-nebula-<date>`).
- **Variables** are set for you, not only for nebula. On Linux they go to `~/.config/nebula/env.sh` (readable by you
  only), which your `.bashrc`, `.zshenv` or `.profile`, those that exist, read with one line nebula adds, and to
  `environment.d` and fish's `conf.d`; on Windows they are your user's variables. Programs you start from then on have
  them.
- **An agent that needs a key** asks with `nebula_env_request`: a box names the variable, the reason and the agent. Paste
  the value and it is saved as a variable, and the agent is told only that it is there and how to load it. Close the box
  and the agent is told you did not give it. If you take more than a minute, the agent goes on and gets a message when you
  answer. Names that change how programs run (`PATH`, `LD_PRELOAD`…) or who pays for Claude (`ANTHROPIC_API_KEY`) are
  refused.

A variable is readable by every program you run, an agent with a shell included. The box keeps the key out of the
conversation, and so away from the model's provider, as long as nothing prints it.

## Connectors

An MCP server set up once reaches the agents of every engine, in the modes it is on for.

- **Higgsfield** (images, video, audio) is `https://mcp.higgsfield.ai/mcp`. It needs a paid plan, and generating spends
  its credits. **Tripo** (3D) is an alpha that works through Blender with its add-on. Any other is added by its address
  or its command. **Unreal Editor** is the editor open on the workspace's machine (see [the board](#the-board)).
- **Signing in** is each engine's: opencode's opens the service's page from Settings; Claude Code's is a command you run
  in a terminal (`claude mcp add`, then `claude mcp login`), which Settings copies for you. Antigravity's agents get the ones that need no sign-in of their own.
- **Ask before each use** is on for a new one, since a use may spend money. Turning it on or off starts an opencode that has
  no agent at work again; with one at work, it applies the next time it starts.

## Sharing between agents

- **Attach context**: the composer takes another agent's goal, last steps and last answer, or the
  whole Case, and sends them with your message.
- **Send to**: under each answer, the other agents' letters add that answer (or the part you selected) to their
  draft as a quote. Asking about a request or a hunk does the same: it goes to the agent's draft, you stay where you
  are, and the toast opens the agent.
- **Load skill**: loads one of opencode's skills into the agent from the composer.
- Agents read each other through the `nebula_agents` tool and the Case through `nebula_catalog`.

## Settings and files

- Settings: `~/.config/nebula/app.json`, `%APPDATA%\nebula\app.json` on Windows (`NEBULA_CONFIG_DIR` overrides).
  `opencode` is looked up on PATH, then where its installers put it: the OpenCode desktop app's `opencode-cli.exe` on
  Windows, `~/.opencode/bin` and `~/.bun/bin`. Holds which opencode to start (or a server
  to attach to), the default model (also picked on the home screen, under the task) and the theme.
- An opencode nebula started that ends while the workspace is open is started again (Claude's agents go on), with a toast saying how it
  ended; one that ends within 20 seconds of starting is reported as failed instead. On Windows it runs without a
  console window.
- A workspace's state: `<folder>/.nebula/app/state.json` (agents, playbook runs, what was reviewed) and
  `<folder>/.nebula/app/catalog.json` (the Case).
- Playbooks: built in, then `~/.config/nebula/playbooks/*.md` and `<folder>/.nebula/playbooks/*.md`. A playbook is
  Markdown with a front matter (`name`, `description`, `danger: true` for those that change production) and one
  numbered step per line.
- The checks you confirmed for each project's board: `boards.json`, beside `app.json`.
- What messages did to the files, to go back to before one: `history/`, beside `app.json`, on the machine the workspace
  is on. It keeps what git does not ignore, once per content and compressed, up to 50,000 files and 300 MB a folder
  (20 MB a file, less in a large folder), and is forgotten after 60 days without use. The repository is not touched.
- The board's worktrees: `~/.local/share/nebula/worktrees`, `%LOCALAPPDATA%\nebula\worktrees` on Windows. Finishing or
  discarding a task removes its own.

## A workspace on another machine

The desktop app can open a workspace on a Linux machine you reach over SSH: on the home screen, the machine picker
under the task box takes a host from your SSH config (or `user@host`). nebula then runs there, with opencode, the
agents, the Case and the workspace's files, and this window is its screen. Its folders are browsed from the window:
type to filter, `Enter` goes in, `Backspace` goes up, a path typed in the filter (`~/cases`) goes there, `+` makes a
folder, and folders that already are workspaces are marked and open with one click. The window title and the
navigation name the host; the command
palette has **Disconnect** and the hosts you used before.

- The other machine needs `nebula-core` on its PATH or in `~/.local/bin` (`just app-remote-install HOST`) and
  at least one of opencode, Claude Code and Antigravity. Its nebula settings and those programs, with their sign-ins, are
  its own.
- nebula uses the system's `ssh` with your keys and no password prompt (`BatchMode`). It starts
  `nebula-core serve --lifeline` there and forwards a local port to it, so nothing listens beyond `127.0.0.1` on
  either machine.
- When the window closes, the connection drops or you disconnect, nebula-core there reads the end of its input and
  ends, closing its opencode. A dropped connection shows a toast with **Reconnect**.

## Security

The core listens on `127.0.0.1` only, on a random port, behind a random token: the agents' MCP endpoint is
`/mcp/<token>`, with a token of its own, which does not open the window's interface. Opencode's own server is started
with a random password. In the desktop app, the UI talks to the core through Tauri's IPC, not the network. The Files
tool reads only inside the workspace (no links out of it, at most 1 MiB a file). The Terminal runs your shell as you,
in the workspace, on the machine nebula runs on. Code Review and Pull requests run `gh` and `glab` with your sign-in;
nebula never signs in for you. Claude's agents run in a helper process that nebula-core writes to its settings folder
(`engines/`) and starts with `node` or `bun`; Antigravity's in `agy acp`. Both talk over standard input and output, and
nothing listens. The
Browser shows a page in a sandboxed frame on its own origin, with no referrer. `nebula-core serve` (development and
tests) also serves the UI and a WebSocket bridge on the same port, with the window's token.

## Development

```bash
just app-dev ~/cases/lume
```

```bash
just app-test
```

- `just app-dev [FOLDER]`: the UI in a browser against a core with throw-away settings, using `opencode` from PATH.
- `just app-window`: the desktop window with the UI reloading from Vite. Needs WebKitGTK 4.1 on Linux.
- `just app-build`: release build and bundles in `app/target/release/bundle`.
- `just app-windows [IMAGE]`: the Windows `nebula.exe` cross-compiled in a container with `cargo-xwin`.
- `just app-test`: core unit tests, UI unit tests, type check, and the whole UI end to end against a fake opencode
  (`app/tests/fake-opencode.ts`), a fake Claude Code (`app/tests/fake-claude.mjs`) and a fake Antigravity CLI
  (`app/tests/fake-agy.mjs`) in Chrome.
- `just app-claude-test`: the core against the Claude Code of this machine, a few short turns with Haiku in a
  throw-away folder. Spends a little of your plan, so it is never run by CI.
- `just app-antigravity-test`: the same for the Antigravity CLI of this machine.
- `NEBULA_TEST_UNREAL=<folder> cargo test -p nebula-core --test unreal_live`, on Windows: a project played with the real engine.
- `NEBULA_TEST_OPENCODE=<opencode> bun app/tests/opencode.live.ts`: providers, connectors and a request for a key against
  a real opencode in a throw-away home, with a script for a model. Spends nothing.
- `just app-board-test OPENCODE`: a whole task of the board with real agents (a free opencode model plans and implements,
  Claude reviews), sent back once on purpose. Spends a little of your plan; `LIVE_REVIEWER=<provider/model>` reviews
  with another model.
- `LOOK=<folder> bunx playwright test coherence` (in `app/`): every screen checked for contrast, names, targets, cut text
  and what falls outside, in both themes, with the pictures in the folder; `LOOK_SIZES=940x620,760x560` for other sizes.
- `just app-model-test OPENCODE MODEL`: the harness against a real opencode and model, in a throw-away home. Spends
  the model's tokens, so it is never run by CI.
- `just app-bench`: the core's own speed.
- `just app-desktop-test`: the built Linux app on WebKitGTK, driven through WebKitWebDriver on a headless sway (needs
  sway and webkit2gtk-4.1). It checks that an answer flows and that what an agent makes shows there too.
- `app/tests/desktop/desktop.spec.ts`: the same flow in the built Windows app, through its webview's debugging port
  (`WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9333` on Windows; `NEBULA_WINDOW_OFFSCREEN=1` keeps
  the window off the screen).

### Measured

On a Ryzen desktop (release build):

- **Core speed** (`just app-bench`):
  - reducing opencode's events into timelines: about 1.5 million events a second;
  - putting an entry in the Case: 4.5 µs;
  - saving 2,500 Case entries: 0.7 ms; loading them: 2 ms.
- **Real model** (`just app-model-test`): opencode 2.5.1 with `opencode/deepseek-v4.1-flash-free`, in WSL, over two
  runs (the free model's latency varies):
  - opencode's server ready: 0.24 s;
  - one agent calling two nebula tools and answering: 3.8 to 11.5 s, 3 steps; its first output after 1.7 s;
  - three agents prompted at once: each wrote its first output after about 0.6 s, and all had answered within 1.1 s.
