# nebula

Workspace nativo para rodar agentes de terminal (Claude Code, Codex, opencode, Gemini e outros) lado a lado, com um operador embutido que os dirige, views ricas e sessões que sobrevivem ao fechamento da janela. Linux e Windows. Projeto público (`enrell/nebula`, MIT), pré-1.0, com releases (último no CHANGELOG: 0.3.0).

## Escopo

- Este arquivo vale para este projeto. Trabalhe só dentro de `~/code/devtools/nebula`.
- Não leia, liste, busque nem altere outras pastas de `~/code` (projetos irmãos, a pasta do grupo, outros grupos), a menos que o Ênrell peça nesta conversa citando o caminho.
- Se a tarefa depender de outro projeto, pare e pergunte antes de abrir.

## Stack

- C++ e Qt Quick/QML (Qt >= 6.5: Quick, WebEngine, WebChannel), libvterm >= 0.3, CMake + Ninja.
- `renderer/`: JavaScript (esbuild, `node --test`); só precisa de `node` se você mexer nele.
- Windows: ConPTY e Win32 em `src/win/`; libvterm de `third_party/libvterm`.

## Comandos

Receitas do `Justfile` (`just` lista todas):

- `just build` / `just run`: build release em `build/` / build e roda o app de verdade.
- `just dev`: build debug em `build-dev/` e instância isolada (socket e estado próprios, QML recarrega do disco). `just watch` reinicia quando o C++ muda.
- `just test`: testes unitários C++ (ctest).
- `just e2e`, `just e2e-persist`, `just e2e-agents`, `just e2e-views`: ponta a ponta contra uma instância descartável.
- `just renderer`: `npm ci && npm test` em `renderer/` (regera `renderer/dist`).
- `just lint` (qmllint) e `just fmt` (clang-format em `src/` e `tests/`).
- `just shot`, `just screenshots`, `just media`: capturas headless.
- `just pkg`, `just release-local`, `just install`, `just system-install`: empacotar e instalar.

## Estrutura

- `src/`: `terminalsession.*`/`terminalview.*` (terminal), `host.*`/`hostclient.*` (daemon de pty), `workspace.*` (espaços, abas, splits), `apiserver.*`/`cli.cpp`/`tools.cpp`/`mcp.cpp` (automação e MCP), `views/`, `win/`.
- `qml/`: a interface. `renderer/`: componentes das views (`src/components`, `src/page`, `test`, `dist`).
- `tests/`: `test_*.cpp`, scripts `e2e_*.sh`, `qml_sanity.sh`, agentes falsos em Python.
- `docs/`: documentação do produto (`usage.md`, `agents.md`, `views.md`, `automation.md`, `install.md`). `docs/agents.md` descreve o recurso de agentes do nebula; não é instrução para você.
- `packaging/`: Arch, AUR e scripts de release.

## Convenções e cuidados

- Leia `CONTRIBUTING.md` antes de mexer e `SECURITY.md` se tocar em socket, MCP, arquivos, comandos ou rede.
- O CI roda os testes do renderer, exige `renderer/dist` igual às fontes (`git diff --exit-code -- dist`), os unitários, os quatro e2e e o `tests/qml_sanity.sh` (falha com qualquer warning de QML); no Windows, build, ctest, empacotamento e `tests/e2e_windows.sh`.
- Mexeu em `renderer/`: rode `just renderer` e commite `renderer/dist` junto.
- Sem warnings novos: o build usa `-Wall -Wextra`.
- Código por plataforma passa por `src/ptyprocess.h`, `src/platform.*`, `src/procinfo.*` e `src/win/`, não por `#ifdef` espalhado.
- Uma fonte de verdade: componentes de view são definidos uma vez em `renderer/src/components`.
- Commits: assunto curto no imperativo com a área na frente (`Views: …`, `Terminal: …`) e corpo dizendo o porquê. Um propósito por PR; mudança visível precisa de imagens geradas por `just screenshots` ou `just media`. Siga `.github/pull_request_template.md`.
- Para testar use `just dev`, `just dctl` e os scripts de teste (HOME descartável). `just run`, `just ctl` e `just events` falam com a instância real, onde podem estar sessões do Ênrell.
- `just install`, `just system-install`, `just pkg` e `just release-local` instalam ou usam docker; só com pedido.
- Código, docs e commits do projeto são em inglês.
