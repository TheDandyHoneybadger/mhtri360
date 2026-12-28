# mhtri360

Recompilador estático para rodar, no Xbox 360 (RGH/JTAG), a **sua própria cópia** de Monster Hunter Tri de Wii
(EUA, `RMHE08`).

> Projeto de fã, não oficial, sem ligação com a Capcom, a Nintendo ou a Microsoft. **Não há nada do jogo aqui**: nem
> código, nem gráficos, nem som. Você precisa do dump do seu próprio disco, e tudo o que é gerado a partir dele fica
> em `build/`, fora do git. Não distribua essa pasta.

## Estado

O renderizador, o som e o controle existem e passam nos testes com programas próprios. Falta conferi-los com o jogo.

- [x] CPU: Broadway → C, com testes contra o PowerPC do qemu
- [x] Sistema: threads, interrupções, tempo, disco e NAND (testado com um programa próprio, não com o jogo)
- [x] Do `.wbfs` à pasta pronta com um `.bat`
- [x] Recompilar o `main.dol` real: no console, o SDK do Wii inicia (OS, NAND, disco, vídeo)
- [x] Recompilar os módulos `.rso` que o jogo carrega do disco (testado com um módulo próprio)
- [x] Boot até o `main` do jogo, que chega ao vídeo de abertura no teste do PC
- [x] Gráficos na GPU: GX → Xenos (vértices, luzes, texturas, TEV), testados no PC com OpenGL
- [x] Controle do Xbox 360 como Classic Controller
- [x] Som: mixer do Wii em uma thread própria, 32 kHz → 48 kHz (testado com um programa próprio)
- [ ] Gráficos e som do jogo conferidos no console
- [x] Saves: gravar, substituir e ler de novo (testado no Xenia com um programa próprio)
- [x] No Xenia, o jogo passa pelo vídeo de abertura e pelo menu e chega à criação do personagem

## Uso (Windows)

1. Baixe este repositório e extraia em uma pasta com uns 10 GB livres.
2. Arraste o seu `.wbfs` (também serve `.iso` ou `.rvz`) em cima do `mhtri360.bat`.
3. O resultado sai em `saida_xbox360`. Copie a pasta inteira para o HDD do console e abra o `default.xex`.

O `.bat` usa o WSL e instala o Debian se faltar. Na primeira vez ele compila o GCC do
[xsdk](https://github.com/xenosworks/xsdk), o que leva de 30 a 90 minutos; depois, só refaz o que mudou.

A `saida_xbox360` fica só com o que o console usa: `default.xex`, `image.bin`, `tmd.bin`, `sys` e `files`. Ela contém o
seu jogo: não envie nem distribua. No console, o jogo cria ao lado a pasta `nand` (os saves), o `shaders.bin` e o
`default.log`. Ao atualizar, copie por cima e deixe a `nand` do console onde está.

Se algo falhar, envie o `default.log`. Se algo **aparecer errado na tela**, aperte os dois analógicos ao mesmo tempo, com o
erro à vista: o controle vibra, e o jogo grava ao lado do `default.log` o `quadro.bin`, com tudo o que desenha aquela cena.
Zipado, ele deixa refazer a cena em um PC (`tests/gx_replay.c`) e ver qual desenho está errado e por quê. Ele contém partes do
jogo: mande só a quem vai cuidar do erro. No Xenia, os dois ficam na pasta `cache`.

Há também um teste no PC: arraste o disco em cima do `tools/diagnostico.bat`, e a
pasta `diagnostico` recebe o relatório da recompilação, o log de 90 segundos de jogo, imagens e o primeiro minuto de som.

Os botões seguem a posição que têm no Classic Controller, e a tela mostra os do Xbox 360:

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

No console, o log de cada vez que o jogo é aberto fica em `default.log`, e o `shaders.bin` guarda os shaders já
compilados, para que as próximas vezes não parem para isso. Ele pode ser apagado: o jogo o faz de novo.

O brilho que o jogo põe sobre a cena, uma cópia borrada dela, vem desligado, para a imagem ficar nítida: um arquivo
`brilho.txt`, mesmo vazio, na pasta do jogo o traz de volta.

Os ícones de botões são os do Xelu, em `botoes/xelu`. Para usar outros, coloque os `.png` na pasta `botoes` (o
`LEIA-ME.txt` dela diz os nomes) e rode o `.bat` de novo.

No Linux:

```bash
tools/build_all.sh jogo.wbfs saida_xbox360   # uma terceira pasta recebe o teste no PC
```

O disco é aberto pelo [nodtool](https://github.com/encounter/nod). Do decomp
([InusualZ/mhtri-decomp](https://github.com/InusualZ/mhtri-decomp)) entram só nomes, endereços e tamanhos das funções.

## Testes

Precisam de `gcc`, `gcc-powerpc-linux-gnu`, `qemu-user` e, para os gráficos, `libegl-dev`, `libgl-dev` e `libgl1-mesa-dri`:

```bash
python3 tests/run_tests.py
```

## Como funciona

- Cada função do jogo vira `void f_XXXXXXXX(Ctx *c)`; o estado da CPU fica em `Ctx` (`runtime/ppc_rt.h`).
- MEM1 e MEM2 ficam em um bloco de 96 MB. Registradores de hardware e *locked cache* vão para um caminho à parte.
- `bctr` vira `switch`: os alvos são as palavras das seções de dados que apontam para dentro da função.
- Módulos `.rso` (`recomp/rso.py`) são carregados em um endereço que só se sabe na hora: o C soma a base, e lê da memória
  o que o ligador do próprio jogo escreveu nas instruções.
- `--replace arquivo.txt` troca funções por versões do host (`hle_<nome>`); a original continua como `orig_<nome>`.
- O escalonador, os mutexes, os alarmes e a fila do disco são os do próprio jogo, recompilados. O host troca só o que
  toca o hardware (`config/replace.txt`): contextos, interrupções, tempo e as chamadas ao IOS.
- Só o SDK guarda endereços do hardware (`config/hardware.txt`). No resto do jogo, um acesso vai direto à memória, sem
  checagem. Se um deles escrever no hardware sem ninguém ver, o log diz `[wrong] ... unseen`.
- O processador do console para se um float não estiver num múltiplo de 4, ou se não houver nada no endereço; o Xenia não
  confere isso. `runtime/rt_trap.c` faz a instrução à mão, escreve `[trap]` no log com o lugar, e o jogo segue. Fora do
  console, todo acesso a float confere o endereço (`RT_LEVEL`), para que os testes peguem isso antes.
- Cada thread do jogo tem uma thread do host, e só uma roda por vez (`runtime/rt_os.c`).
- O disco é a pasta extraída, e a NAND é a pasta `nand` ao lado dela (`runtime/rt_ios.c`). O teste no PC usa outra,
  `nand_teste`. Um save é escrito em `nand/tmp` e copiado para a pasta final, porque o console não move arquivos entre pastas; o
  log mostra `[ios] saved` quando dá certo e `[ios] can't` quando não dá.
- Gráficos: `runtime/gx_fifo.c` lê, em uma thread própria, os comandos que o jogo manda ao GX, inclusive as *display
  lists*. `gx_shader.c` escreve em SPIR-V um shader para cada combinação de luzes, coordenadas e TEV, e no console o xsdk
  o compila na primeira vez que aparece. Os vértices são decodificados por mais duas threads, e outra
  (`gpu_queue.c`) entrega os desenhos à GPU; o jogo só espera até a memória dele ter sido lida. `gpu_xenos.c` desenha em 1280x720 na GPU do Xbox 360; `gpu_gl.c` faz o mesmo no
  PC, para testes e capturas. Não há renderização por software no console.
- Som: a biblioteca AX do jogo manda ao DSP uma lista de comandos a cada 3 ms. `runtime/ax_mix.c` a executa em outro
  núcleo, e `rt_audio.c` leva o resultado às caixas de som; se elas param de pedir som, abre-as de novo. O jogo só recebe o aviso do DSP quando a lista termina.
  O eco (`runtime/ax_reverb.c`) roda nesse mesmo núcleo, e não no tempo do jogo.
- O controle entra no lugar da biblioteca do Wii Remote (`runtime/rt_pad.c`).
- `runtime/game.c` ajuda funções do próprio jogo: o brilho sobre a cena, que lia pixels da tela um a um, é feito na GPU;
  o jogo é avisado de que a tela é 16:9 e usa a câmera e o layout que já tem para ela; e os botões mostrados são os do
  Classic Controller. Os que estão na tabela `drawings` saem como os do Xbox 360: A, B, X, LB, RB, Start, Back,
  o direcional e o analógico esquerdo apertado (o B do Wii Remote). Faltam o Y (o X do Classic Controller), LT e RT. `tools/icones.py` põe os `.png` no programa, e `runtime/gx_icon.c` os entrega à GPU.
- No teste no PC e no Xenia, o log também traz, em linhas `[drawing]`, o desenho dos botões e, com o
  número 999, a folha inteira deles.
- Para achar os outros botões, o teste no PC (em `diagnostico/capturas`) e o Xenia (em `cache\folhas`) guardam as folhas de sprites
  que o jogo usa, `folha_*`, e a lista das partes desenhadas, `folhas.txt`. O console não grava nada disso.
- As linhas `[time]` do log medem, por quadro, a CPU (o jogo, o renderizador, os vértices e a thread da GPU) e, à parte, a GPU,
  pelo relógio dela mesma: se o último pixel sai logo depois do último comando, quem limita é a CPU; se demora, é a GPU.
  A última delas divide o tempo do jogo em lógica, modelos, desenho, som e espera.
- Desenhos seguidos que precisam do mesmo vão à GPU como um só, mesmo que o jogo tenha mexido em registradores entre eles, e
  mesmo que cada um tenha a sua matriz: cada vértice leva o número da dele. O log diz quantos se juntaram e o que separou os outros.
- `runtime/g3d.c` faz com vetores o que a biblioteca de modelos do jogo faz com cada matriz: levá-la à câmera e dobrar as
  peles pelos ossos. Nas primeiras vezes, e de vez em quando, o código do jogo roda também; se algo sair diferente, o log
  mostra `[g3d]` e o do jogo volta a valer.
- As linhas `[slow]` dizem onde o jogo gasta o tempo: a função que fez a última chamada, vista a cada milissegundo.
- Os registradores do Wii são variáveis locais do C (`recomp/flow.py`): uma análise do programa todo decide o que passa
  como argumento e deixa de fora o que cada função só guarda e devolve. O 360 para uns 40 ciclos quando lê o que acabou
  de gravar, então quase nada pode ir e voltar da memória.
- Vídeos: `runtime/thp.c` decodifica os quadros THP com vetores, no lugar do decodificador do SDK.
- Acesso a endereço inválido vai para o log (`[wrong]`, com as chamadas até ali) e o jogo segue.
- Instrução sem tradução para com uma mensagem. O primeiro uso de cada registrador de hardware vai para o log.

O console é acessado pelo [xsdk](https://github.com/xenosworks/xsdk). O port de NSMBW
([Matherzinho/NSMBW---Xbox-360-Port](https://github.com/Matherzinho/NSMBW---Xbox-360-Port)) serviu de referência sobre a
GPU do console, e o mixer de som foi portado dele.

No Xenia Canary, abra o `default.xex` normalmente. Ele não emula o controlador de vídeo nem deixa gravar na pasta do
jogo, então lá as imagens passam pelo kernel e os saves ficam em `cache:\nand`. O log fica na pasta `cache` do Xenia.

## Limites conhecidos

- `fres`, `frsqrte` e as versões *paired* dão o valor exato, não a estimativa de 12 bits do Wii.
- Os registradores de hardware só guardam o que é escrito, salvo os poucos em que o código espera.
- Gráficos: a cópia do buffer de profundidade, as leituras de pixels pela CPU e o *emboss* ainda não são feitos.
- Rede não tem dispositivo: o jogo recebe "não existe". O alto-falante do Wii Remote não toca.
- `exposed_by`, no `report.json`, lista as funções que estragam registradores dos outros: quem as chama perde as variáveis locais.

## Licença

[GPL-3.0](LICENSE). Partes de terceiros:

| Arquivo | Origem | Licença |
| --- | --- | --- |
| `runtime/ax_mix.c` | [NSMBW---Xbox-360-Port](https://github.com/Matherzinho/NSMBW---Xbox-360-Port) (Matherzin / Lil Matt), sobre [NSMBWiicompiled](https://github.com/ral1009/NSMBWiicompiled) e [WiiCompiled](https://github.com/patchzyy/Wiicompiled) | GPL-3.0 |
| `runtime/dsp_coef.inc` | [Dolphin Emulator](https://github.com/dolphin-emu/dolphin), `Data/Sys/GC/dsp_coef.bin` | GPL-2.0-or-later |
| `botoes/xelu` | [FREE Controller & Keyboard Prompts](https://thoseawesomeguys.com/prompts/), de Nicolae (Xelu) Berbece | CC0 |

O [xsdk](https://github.com/xenosworks/xsdk) (MIT) e o [mhtri-decomp](https://github.com/InusualZ/mhtri-decomp) (CC0) são
baixados pelo `.bat` e não fazem parte deste repositório. A licença vale para o código daqui, não para o jogo.
