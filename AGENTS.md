# nebula

App de desktop para investigações feitas por vários agentes do opencode lado a lado, com um motor forense (`nebula-fx`) por trás. Linux e Windows. Projeto público (`enrell/nebula`, MIT), pré-1.0. A janela antiga em Qt/QML foi removida; os releases até o 0.6.0 são dela.

## Escopo

- Este arquivo vale para este projeto. Trabalhe só dentro de `~/code/devtools/nebula`.
- Não leia, liste, busque nem altere outras pastas de `~/code` (projetos irmãos, a pasta do grupo, outros grupos), a menos que o Ênrell peça nesta conversa citando o caminho.
- Se a tarefa depender de outro projeto, pare e pergunte antes de abrir.

## Stack

- `app/`: Tauri 2, núcleo em Rust (`app/core`, binário `nebula-core`), interface em Svelte 5 + TypeScript, bun, Playwright.
- `src/`: `nebula-fx`, o motor forense, em C++20 com Qt >= 6.5 (só Core, Network e Qml) e CMake.
- `renderer/`: JavaScript (esbuild, `node --test`), o formato `.neb` dos relatórios; só precisa de `node` se você mexer nele.

## Comandos

Receitas do `Justfile` (`just` lista todas):

- `just app-dev <pasta>`: a interface no navegador contra um núcleo descartável. `just app-window`: a janela, recarregando do Vite.
- `just app-test`: testes do núcleo e da interface, tipos e ponta a ponta com opencode falso. `just app-desktop-test`: o app Linux de verdade, headless.
- `just app-shots <pasta>`: capturas de todas as telas.
- `just app-build` / `just app-windows` / `just app-remote-install <host>`: build e bundles / Windows via docker / `nebula-core` em outra máquina.
- `just fx-build`, `just fx-test`, `just e2e-forensics`, `just e2e-opencode`: o motor forense e os testes dele.
- `just renderer`: `npm ci && npm test` em `renderer/` (regera `renderer/dist`). `just fmt`: clang-format.

## Estrutura

- `app/core/src/`: cliente do opencode (`opencode.rs`), harness (`harness.rs`), timelines, catálogo, MCP e ponte da UI (`web.rs`). `app/src/`: telas, componentes e ferramentas. `app/src-tauri/`: a janela. `app/tests/`: opencode falso, e2e e testes do desktop.
- `src/forensics/`: o caso, a tabela de métodos e cada área. `src/tools.cpp`, `src/mcp.cpp`: MCP. `src/views/`: conferência dos relatórios.
- `forensics/`: arquivos embutidos no `nebula-fx` (papéis, playbooks, plugin do opencode, scripts Frida).
- `tests/`: testes do motor forense. `docs/`: `app.md` e `forensics.md`.

## Convenções e cuidados

- Leia `CONTRIBUTING.md` antes de mexer e `SECURITY.md` se tocar em socket, MCP, arquivos, comandos ou rede.
- O CI roda `just app-test`, os unitários do motor (Linux e Windows), os e2e forenses e exige `renderer/dist` igual às fontes.
- Mexeu em `renderer/`: rode `just renderer` e commite `renderer/dist` junto.
- Sem warnings novos: o build usa `-Wall -Wextra`.
- No C++, código por plataforma passa por `src/platform.*`, não por `#ifdef` espalhado.
- Uma fonte de verdade: componentes de view são definidos uma vez em `renderer/src/components`.
- Commits: assunto curto no imperativo com a área na frente (`App: …`, `Forensics: …`) e corpo dizendo o porquê. Um propósito por PR; mudança visível precisa de imagens geradas por `just app-shots`. Siga `.github/pull_request_template.md`.
- Para testar use os scripts de teste e `just app-dev` (configuração descartável). O app instalado, `~/.config/nebula` e o serviço do opencode são do Ênrell: não mexa.
- `just app-build`, `just app-windows` e `just app-remote-install` empacotam, usam docker ou instalam; só com pedido.
- Código, docs e commits do projeto são em inglês.
