# mhtri360

**Monster Hunter Tri, do Wii, rodando no Xbox 360 (RGH/JTAG), a partir do seu próprio disco.**

> ### ⚠️ Versão beta
>
> O port ainda está em testes. Dá para jogar, mas espere erros visuais e de som, e travamentos em partes que ninguém testou.
> **Guarde uma cópia da pasta `nand`, onde ficam os saves**, e veja [o que já se sabe](#o-que-já-se-sabe) antes de começar.
>
> **[Baixar a versão mais nova](../../releases)**

> ### 🤖 Este projeto foi feito com inteligência artificial
>
> **Todo o código escrito para este projeto, os testes e a documentação (inclusive este texto) foram gerados por IA**: o
> Claude, da Anthropic, pelo Claude Code. Todos os commits são dele. A pessoa responsável pelo repositório decidiu o que
> fazer, pediu as mudanças e testou no Xbox 360 e no Xenia.
>
> O código tem testes automáticos, mas código de IA pode ter erros que ninguém notou. Use por sua conta e **guarde uma
> cópia dos seus saves**. O que veio de outras pessoas está em [Créditos](#créditos-e-licença).

> **Não há nada do jogo aqui**: nem código, nem gráficos, nem som. Você precisa do dump do seu próprio disco. É um projeto
> de fã, não oficial, sem ligação com a Capcom, a Nintendo ou a Microsoft.

## O que é

Não é um emulador nem um jogo pronto para baixar. É um **recompilador estático**: ele lê o programa do Wii no seu disco,
traduz cada função para C e compila tudo como um programa de Xbox 360. As partes que falavam com o hardware do Wii (vídeo,
som, controle, disco e saves) foram trocadas por código novo, feito para o Xbox 360.

```
seu disco (.wbfs)  →  código do jogo em C  →  default.xex + arquivos do jogo  →  Xbox 360
```

Tudo acontece no seu PC, com um `.bat`.

## Como está

| | |
| --- | --- |
| Abertura, menus, criação do personagem | funciona |
| Vila e caçadas | funciona, a 30 quadros por segundo na maior parte do tempo no console (medido na v24) |
| Imagem | 1280x720, 16:9, desenhada pela GPU |
| Som e vídeos | funciona |
| Saves | funciona, em uma pasta ao lado do jogo |
| Controle do Xbox 360, com os ícones dele na tela | funciona; Y, LT e RT ainda aparecem com o desenho do Wii |
| Conquistas no perfil do Xbox, para quem quiser | 57; testadas no Xenia com um save simulado, ainda não no console |
| Jogo em rede | não funciona |
| Som do alto-falante do Wii Remote | não funciona |

### O que já se sabe

A versão atual é a **v35 beta**. As mudanças mais recentes estão em [Releases](../../releases).

- **O jogo não foi testado do começo ao fim.** Foram testados os menus, a criação do personagem, a vila e algumas caçadas.
- **No Xbox 360, nada desde a v29 foi testado.** A última testada nele foi a v28, e ela travou o console inteiro uma vez,
  durante uma caçada: foi preciso tirar da tomada. As causas possíveis que apareceram no código foram corrigidas na v31, mas não
  há confirmação de que era uma delas. A v34 rodou no Xenia, em cenas pesadas, sem erros no log.
- **Se a GPU do console parar, a imagem fica parada.** O port não reinicia o console sozinho.
- **O som pode falhar por um instante** em carregamentos e trocas de cena.
- **Não há jogo em rede**, e só a versão americana do disco funciona.

Achou um erro? Abra uma [issue](../../issues) com a versão, onde aconteceu, se foi no Xbox 360 ou no Xenia, e o `default.log`. **Não
envie arquivos do jogo.**

## O que você precisa

- **O seu disco** de Monster Hunter Tri de Wii, versão **americana** (`RMHE08`), em `.wbfs`, `.iso` ou `.rvz`. Outras
  versões são recusadas.
- **Um PC com Windows** 10 ou 11, internet e uns 10 GB livres. O `.bat` usa o WSL (o Linux dentro do Windows) e instala o
  Debian se faltar.
- **Um Xbox 360 com RGH ou JTAG**, ou o emulador Xenia Canary.

## Passo a passo

1. Baixe o `mhtri360-….zip` da versão mais nova em [**Releases**](../../releases), ou este repositório em **Code → Download
   ZIP**, e extraia.
2. Arraste o seu `.wbfs` em cima do **`mhtri360.bat`**.
   - Se ele pedir para reiniciar o PC, reinicie e arraste de novo.
   - Se pedir usuário e senha, crie os do Linux, digite `exit` e arraste de novo.
3. Espere. Na primeira vez ele compila o compilador do Xbox 360, o que leva de **30 a 90 minutos**. Depois, só refaz o que
   mudou.
4. No fim, a pasta **`saida_xbox360`** se abre. Copie-a inteira para o HDD ou USB do console.
5. No console, abra o **`default.xex`**.

Se o `.bat` parar no meio, rode de novo: ele continua de onde parou.

> A `saida_xbox360` contém o **seu jogo**. Não envie nem distribua, nem o `default.xex`.

### Para atualizar

Baixe a versão nova, rode o `.bat` com ela e copie a pasta por cima da antiga. **Não apague a pasta `nand` do console: são
os seus saves.**

### O que o jogo cria ao lado do `default.xex`

| | |
| --- | --- |
| `nand` | os seus saves; guarde uma cópia |
| `shaders.bin` | os shaders já compilados, para não parar de novo nas próximas vezes; pode ser apagado |
| `conquistas.txt` | a sua resposta sobre as conquistas; apague para o jogo perguntar de novo |
| `default.log` | o que aconteceu na última vez que o jogo foi aberto |

## Controles

Cada botão fica na posição que tem no Classic Controller do Wii, e a tela mostra os do Xbox 360:

| Classic Controller | A | B | X | Y | L | R | ZL | ZR | + | − |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Xbox 360 | B | A | Y | X | LB | RB | LT | RT | Start | Back |

O jogo começa no *Classic Style 1*, o do manual. Os outros estilos continuam nas opções do jogo:

| No Xbox 360 | O que faz |
| --- | --- |
| Analógico esquerdo | andar |
| Analógico direito, direcional | câmera |
| LB | centralizar a câmera; segurado, a janela de itens (X e B escolhem) |
| RB (segurado) | correr |
| LT / RT | subir / mergulhar, na água |
| Y | sacar a arma, atacar |
| X | usar o item |
| B | coletar, minerar, entalhar, escalar |
| A | esquivar, agachar, cancelar |
| Start | chute; na água, investida |
| Back | menu do jogo |

Em listas como a do Armory, o jogo mostra "Pointer": segure o analógico esquerdo apertado, mova o ponteiro com o direito (ou
com o direcional) e escolha com B. No Wii isso era o B do Wii Remote. O aviso da correia do Wii Remote, ao abrir o jogo, é
pulado, e a conferência do save ("Wii System Memory") é feita sem a sua janela, que só aparece se houver um erro.

## Conquistas

São 57, com 1000 G ao todo: as missões da vila, os prêmios do Guild Card, as coroas dos monstros e outras. Quem já tem um save
recebe na vila as que já ganhou.

> ⚠️ **Risco de banimento.** Um jogo que não é oficial aparece no seu perfil. Se esse perfil ou esse console entrar na Xbox
> Live, isso pode causar um banimento. Na dúvida, escolha "Sem conquistas" ou use um perfil local.

Ao abrir, o jogo pergunta se você quer conquistas no perfil que está conectado, e a escolha fica guardada para esse perfil.
Vale para perfis locais e da Live. Sem a sua confirmação, nada é gravado no perfil. Sem nenhum perfil conectado, o jogo não
pergunta e não há conquistas. Para mudar de ideia, apague o `conquistas.txt` da pasta do jogo.

Para usar as suas próprias imagens e nomes, veja [`conquistas/LEIA-ME.txt`](conquistas/LEIA-ME.txt).

## Opções

- **Brilho da cena:** o jogo do Wii põe sobre a imagem uma cópia borrada dela. Aqui isso vem desligado, para a imagem ficar
  nítida. Para trazer de volta, crie um arquivo `brilho.txt`, mesmo vazio, na pasta do jogo.
- **Ícones dos botões:** coloque os seus `.png` na pasta `botoes` (o [`LEIA-ME.txt`](botoes/LEIA-ME.txt) diz os nomes) e
  rode o `.bat` de novo.

## No Xenia

- Use o Xenia Canary de **17/11/2026 ou mais novo**. Nos anteriores, partes do personagem podem ficar transparentes por um
  instante.
- Na primeira visita a um lugar pode haver uma pequena pausa, enquanto o emulador prepara os materiais novos.
- Os saves e o log ficam na pasta `cache` do Xenia, porque ele não deixa gravar na pasta do jogo.

## Se algo der errado

| O que acontece | O que fazer |
| --- | --- |
| "este disco e ...; so a versao americana (RMHE08) e suportada" | o disco é de outra região; não há suporte |
| "nao consegui baixar os fontes da toolchain" | a internet caiu; rode de novo |
| O `.bat` parou em outro ponto | leia a mensagem em vermelho e rode de novo; ele continua de onde parou |
| No Xenia, partes do personagem transparentes | atualize o Xenia; se continuar, use `async_shader_compilation = false` na configuração dele |
| A imagem para e não volta | a GPU pode ter parado. O `default.log` diz em qual desenho, em linhas `[gpu]`; abra uma [issue](../../issues) com ele |
| O jogo fecha, trava ou não salva | abra uma [issue](../../issues) com o `default.log` e diga a versão e onde aconteceu |

Se o console nem chega a abrir o jogo, arraste o disco em cima do `tools/diagnostico.bat`: ele roda 90 segundos do jogo no
PC e guarda o log na pasta `diagnostico`. As imagens e o som dessa pasta são do jogo: **não os publique**.

## Para quem quer mexer no código

| Pasta | O que tem |
| --- | --- |
| `recomp/` | o recompilador, em Python: do programa do Wii para C |
| `runtime/` | o que substitui o hardware do Wii: gráficos, som, controle, disco e saves |
| `config/` | as funções do jogo que são trocadas por versões novas |
| `conquistas/` | a lista das conquistas |
| `tests/` | os testes, que não precisam do jogo |
| `tools/` | a construção e o diagnóstico |

[**Como funciona por dentro**](docs/COMO-FUNCIONA.md) explica cada parte, os testes e os limites conhecidos. No Linux, sem o
`.bat`:

```bash
tools/build_all.sh jogo.wbfs saida_xbox360
```

## Créditos e licença

O código novo foi escrito por IA, mas se apoia no trabalho destas pessoas e projetos:

- [mhtri-decomp](https://github.com/InusualZ/mhtri-decomp), de InusualZ e colaboradores: os nomes, endereços e tamanhos das
  funções do jogo. O código dele não é usado aqui.
- [xsdk](https://github.com/xenosworks/xsdk): o compilador e as bibliotecas para o Xbox 360.
- [NSMBW---Xbox-360-Port](https://github.com/Matherzinho/NSMBW---Xbox-360-Port): o mixer de som veio dele, e ele serviu de
  referência sobre a GPU do console.
- [nodtool](https://github.com/encounter/nod): abre o disco.

Este projeto usa a licença [GPL-3.0](LICENSE). Ela vale para o código daqui, não para o jogo. Arquivos de terceiros:

| Arquivo | Origem | Licença |
| --- | --- | --- |
| `runtime/ax_mix.c` | [NSMBW---Xbox-360-Port](https://github.com/Matherzinho/NSMBW---Xbox-360-Port) (Matherzin / Lil Matt), sobre [NSMBWiicompiled](https://github.com/ral1009/NSMBWiicompiled) e [WiiCompiled](https://github.com/patchzyy/Wiicompiled) | GPL-3.0 |
| `runtime/dsp_coef.inc` | [Dolphin Emulator](https://github.com/dolphin-emu/dolphin), `Data/Sys/GC/dsp_coef.bin` | GPL-2.0-or-later |
| `botoes/xelu` | [FREE Controller & Keyboard Prompts](https://thoseawesomeguys.com/prompts/), de Nicolae (Xelu) Berbece | CC0 |

O [xsdk](https://github.com/xenosworks/xsdk) (MIT) e o [mhtri-decomp](https://github.com/InusualZ/mhtri-decomp) (CC0) são
baixados pelo `.bat` e não fazem parte deste repositório.
