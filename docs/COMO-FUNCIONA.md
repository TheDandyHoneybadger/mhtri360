# Como o mhtri360 funciona por dentro

Este documento é para quem quer mexer no código. Para só usar, basta o [README](../README.md).

> Como o resto do projeto, este texto e o código que ele descreve foram escritos por **inteligência artificial** (Claude,
> da Anthropic).

## Recompilador (`recomp/`)

- Cada função do jogo vira `void f_XXXXXXXX(Ctx *c)`; o estado da CPU fica em `Ctx` (`runtime/ppc_rt.h`).
- MEM1 e MEM2 ficam em um bloco de 96 MB. Registradores de hardware e *locked cache* vão para um caminho à parte.
- `bctr` vira `switch`: os alvos são as palavras das seções de dados que apontam para dentro da função.
- Módulos `.rso` (`recomp/rso.py`) são carregados em um endereço que só se sabe na hora: o C soma a base, e lê da memória
  o que o ligador do próprio jogo escreveu nas instruções.
- `--replace arquivo.txt` troca funções por versões do host (`hle_<nome>`); a original continua como `orig_<nome>`.
- Os registradores do Wii são variáveis locais do C (`recomp/flow.py`): uma análise do programa todo decide o que passa
  como argumento e deixa de fora o que cada função só guarda e devolve. O 360 para uns 40 ciclos quando lê o que acabou
  de gravar, então quase nada pode ir e voltar da memória.
- Instrução sem tradução para com uma mensagem. O primeiro uso de cada registrador de hardware vai para o log.

## Sistema: threads, disco, saves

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
- O controle entra no lugar da biblioteca do Wii Remote (`runtime/rt_pad.c`).
- Acesso a endereço inválido vai para o log (`[wrong]`, com as chamadas até ali) e o jogo segue.

## Gráficos

- `runtime/gx_fifo.c` lê, em uma thread própria, os comandos que o jogo manda ao GX, inclusive as *display
  lists*. `gx_shader.c` escreve em SPIR-V um shader para cada combinação de luzes, coordenadas e TEV, e no console o xsdk
  o compila na primeira vez que aparece. Os vértices são decodificados por mais duas threads, e outra
  (`gpu_queue.c`) entrega os desenhos à GPU; o jogo só espera até a memória dele ter sido lida. `gpu_xenos.c` desenha em 1280x720 na GPU do Xbox 360; `gpu_gl.c` faz o mesmo no
  PC, para testes e capturas. Não há renderização por software no console.
- Desenhos seguidos que precisam do mesmo vão à GPU como um só, mesmo que o jogo tenha mexido em registradores entre eles, e
  mesmo que cada um tenha a sua matriz: cada vértice leva o número da dele. O log diz quantos se juntaram e o que separou os outros.
  Peças rígidas (uma matriz para a peça toda) e pele (cada vértice já traz a sua) nunca vão juntas: a matriz da peça ficaria no
  lugar de uma das da pele.
- `runtime/g3d.c` faz com vetores o que a biblioteca de modelos do jogo faz com cada matriz: levá-la à câmera e dobrar as
  peles pelos ossos. Nas primeiras vezes, e de vez em quando, o código do jogo roda também; se algo sair diferente, o log
  mostra `[g3d]` e o do jogo volta a valer.
- `runtime/game.c` ajuda funções do próprio jogo: o brilho sobre a cena, que lia pixels da tela um a um, é feito na GPU;
  o jogo é avisado de que a tela é 16:9 e usa a câmera e o layout que já tem para ela; e os botões mostrados são os do
  Classic Controller. Os que estão na tabela `drawings` saem como os do Xbox 360: A, B, X, LB, RB, Start, Back,
  o direcional e o analógico esquerdo apertado (o B do Wii Remote). Faltam o Y (o X do Classic Controller), LT e RT. `tools/icones.py` põe os `.png` no programa, e `runtime/gx_icon.c` os entrega à GPU.
- Vídeos: `runtime/thp.c` decodifica os quadros THP com vetores, no lugar do decodificador do SDK.
- O Xenia compila os pipelines em outras threads e, até um ficar pronto, pula o desenho ou grava só a profundidade dele:
  cabelo e roupas transparentes. Ele só espera quando o alvo é pequeno, então, só no emulador, `gpu_xenos.c` desenha antes
  cada combinação nova de shaders e estado em um alvo de 80x16, fora da imagem.
- Texturas com furos (folhas, cabelo, barras de roupa): no CMPR do Wii o furo guarda a cor média do bloco, e no DXT1 do Xbox
  ele é preto, o que escurecia o contorno. `fill_holes`, em `runtime/gx_texture.c`, as guarda em RGBA enquanto há memória.
- O jogo pede, por textura, quanto adiantar ou atrasar os níveis menores (LOD bias), e o port segue isso. O que é recortado
  por um teste de alfa alto usa sempre pelo menos um nível mais nítido, para as plantas ao longe não virarem pontos. Isso é
  do port, não do Wii (`cut_out`, em `runtime/gx_fifo.c`).

## Som

- A biblioteca AX do jogo manda ao DSP uma lista de comandos a cada 3 ms. `runtime/ax_mix.c` a executa em outro
  núcleo, e `rt_audio.c` leva o resultado às caixas de som; se elas param de pedir som, abre-as de novo. O jogo só recebe o aviso do DSP quando a lista termina.
  O eco (`runtime/ax_reverb.c`) roda nesse mesmo núcleo, e não no tempo do jogo.
- Em cenas pesadas o jogo se atrasa e depois pede vários blocos de som seguidos. `rt_hw.c` só começa um bloco quando a lista
  do seguinte terminou; antes disso a biblioteca pulava uma mixagem e repetia o bloco anterior, o que soava como um tremor.
  Também espera o jogo acabar o trabalho dele para o bloco anterior, que ele faz com as interrupções ligadas; nesse meio-tempo o
  port não descansa a CPU (`rt_os.c`), senão o trabalho não acabaria a tempo.

## Conquistas

- `conquistas/lista.txt` tem o número, os pontos, o desenho, a regra e os textos de cada uma. `tools/conquistas.py` faz dela o
  `conquistas.h`, com as regras, e o `conquistas.bin`, o banco XDBF em que o console procura nomes e imagens.
- O banco é grande demais para o lugar onde o `elf2xex.py` do xsdk põe o nome do jogo. Então ele vai nos dados do programa, e
  `tools/xex.py` só diz ao `.xex` onde ele está.
- `runtime/achieve.c` não conta nada por conta própria: a cada dois segundos, depois que a vila aparece uma vez, pergunta ao save
  com as funções do próprio jogo. As estrelas das missões e os números de cada uma vêm da lista que o jogo carrega; monstros e
  códices são achados pelo nome. O log diz o que foi achado, em linhas `[awards]`.
- Quem fala com o console é a thread do vigia. A pergunta é uma janela do próprio console, e o jogo só começa depois da resposta.
  As conquistas vão por `XMsgStartIORequest` (aplicativo 0xFB, mensagem 0xB0008), sem parar o jogo.
- O que cada passo da história significa foi lido no código do decomp, e não conferido com um save de verdade.

## Quando algo para

- A GPU do console lê os comandos da memória. Se o título termina enquanto outra thread ainda os escreve, ela executa lixo e
  o console inteiro trava, até sair da tomada. Por isso todo fim passa por `rt_end`, em `runtime/rt_watch.c`, que antes
  para as threads da GPU e do som.
- O console nunca é reiniciado, e uma falha não encerra o jogo. O que o código do jogo pede de errado é deixado de lado e anotado no log:
  endereços sem nada (`runtime/rt_trap.c`), chamadas a funções que não existem e instruções sem tradução (`rt_core.c`).
- Uma pilha que transborda também trava o console inteiro. As pilhas das threads do jogo têm 2 MB, a da principal 4 MB, e
  as chamadas que chegariam ao fim delas são deixadas de lado: em `rt_call` e nas funções recursivas, que o recompilador
  encontra (`find_circles`, em `recomp/flow.py`).
- Antes de cada desenho, `fit`, em `runtime/gpu_xenos.c`, confere as quantidades, o recorte e a área.
- Números que não são números (NaN e infinito), nas constantes e nos vértices, vão para a GPU como zero.
- Um endereço do jogo alcança 1 GB a partir de onde fica a memória dele. `rt_reserve`, em `runtime/rt_memory.h`, a põe o mais
  baixo que consegue: em 0x40000000 esse alcance termina antes da memória do sistema do console. As pilhas das threads e os
  registradores da GPU ainda ficam dentro dele. O log diz o lugar, em `[boot] the game's memory is at`.
- Se a GPU se atrasa, o jogo espera por ela, sem encher a fila de comandos. Ela não é reiniciada. Depois de 5 segundos sem
  avançar, o log diz em qual desenho ela parou.
- O vigia, em `rt_watch.c`, só anota no log, em linhas `[watch]`, o que o jogo estava fazendo se ele passar 20 segundos parado.
- A vibração do controle é pedida por essa thread, no máximo a cada 40 ms.

## O que o log conta

- As linhas `[time]` do log medem, por quadro, a CPU (o jogo, o renderizador, os vértices e a thread da GPU) e, à parte, a GPU,
  pelo relógio dela mesma: se o último pixel sai logo depois do último comando, quem limita é a CPU; se demora, é a GPU.
  A última delas divide o tempo do jogo em lógica, modelos, desenho, som e espera.
- As linhas `[slow]` dizem onde o jogo gasta o tempo: a função que fez a última chamada, vista a cada milissegundo.
- No teste no PC e no Xenia, o log também traz, em linhas `[drawing]`, o desenho dos botões e, com o
  número 999, a folha inteira deles.
- Para achar os outros botões, o teste no PC (em `diagnostico/capturas`) e o Xenia (em `cache\folhas`) guardam as folhas de sprites
  que o jogo usa, `folha_*`, e a lista das partes desenhadas, `folhas.txt`. O console não grava nada disso.

## Testes

Precisam de `gcc`, `gcc-powerpc-linux-gnu`, `qemu-user` e, para os gráficos, `libegl-dev`, `libgl-dev` e `libgl1-mesa-dri`:

```bash
python3 tests/run_tests.py
```

## Limites conhecidos

- `fres`, `frsqrte` e as versões *paired* dão o valor exato, não a estimativa de 12 bits do Wii.
- Os registradores de hardware só guardam o que é escrito, salvo os poucos em que o código espera.
- Gráficos: a cópia do buffer de profundidade, as leituras de pixels pela CPU e o *emboss* ainda não são feitos.
- Rede não tem dispositivo: o jogo recebe "não existe". O alto-falante do Wii Remote não toca.
- `exposed_by`, no `report.json`, lista as funções que estragam registradores dos outros: quem as chama perde as variáveis locais.
