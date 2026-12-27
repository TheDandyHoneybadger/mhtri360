# mhtri360

Recompilador estático para rodar, no Xbox 360 (RGH/JTAG), a **sua própria cópia** de Monster Hunter Tri de Wii
(EUA, `RMHE08`).

> Projeto de fã, não oficial, sem ligação com a Capcom, a Nintendo ou a Microsoft. **Não há nada do jogo aqui**: nem
> código, nem gráficos, nem som. Você precisa do dump do seu próprio disco, e tudo o que é gerado a partir dele fica
> em `build/`, fora do git. Não distribua essa pasta.

## Estado

O jogo **ainda não roda**. Pronto: a tradução da CPU, testada sem arquivos do jogo.

- [x] Leitor de DOL e do mapa de símbolos do decomp
- [x] Broadway → C: inteiros, ponto flutuante, *paired singles*, tabelas de `switch`
- [x] Testes contra o PowerPC do qemu
- [ ] Recompilar o `main.dol` real e tratar o que aparecer
- [ ] Sistema: threads, memória, disco, tempo (no lugar do SDK do Wii)
- [ ] Boot até o `main` do jogo
- [ ] Gráficos: GX → Xenos (vértices, texturas, TEV)
- [ ] Áudio, controles, saves
- [ ] `.xex` com o [xsdk](https://github.com/xenosworks/xsdk)

## Uso

O decomp ([InusualZ/mhtri-decomp](https://github.com/InusualZ/mhtri-decomp)) entra só como mapa: nomes, endereços e
tamanhos das funções, lidos de um clone seu.

```bash
git clone --depth 1 https://github.com/InusualZ/mhtri-decomp external/mhtri-decomp
```

Coloque o executável do seu disco em `orig/RMHE08/sys/main.dol` e rode:

```bash
python3 recomp/recomp.py --dol orig/RMHE08/sys/main.dol --sha1 bf4850739478caaedfe675949eb7c28595a7fde9 --symbols external/mhtri-decomp/config/RMHE08/symbols.txt --out build/gen
```

`build/gen/report.json` lista o que foi coberto, as instruções sem tradução e os desvios para endereços desconhecidos.

## Testes

Precisam de `gcc`, `gcc-powerpc-linux-gnu` e `qemu-user`:

```bash
python3 tests/run_tests.py
```

## Como funciona

- Cada função do jogo vira `void f_XXXXXXXX(Ctx *c)`; o estado da CPU fica em `Ctx` (`runtime/ppc_rt.h`).
- MEM1 e MEM2 ficam em um bloco de 96 MB. Registradores de hardware e *locked cache* vão para um caminho à parte.
- `bctr` vira `switch`: os alvos são as palavras das seções de dados que apontam para dentro da função.
- `--replace arquivo.txt` troca funções por versões do host (`hle_<nome>`). É assim que o SDK do Wii será substituído.
- Instrução sem tradução ou acesso a hardware para com uma mensagem, em vez de seguir com um valor errado.

## Limites conhecidos

- `fres`, `frsqrte` e as versões *paired* dão o valor exato, não a estimativa de 12 bits do Wii.
- Formas que registram overflow (`addo`...) e ponto flutuante com `.` não são traduzidas.
- Não há threads nem interrupções: cada uma virá com a camada de sistema.
- Os registradores ficam na memória; mantê-los em variáveis locais é o próximo ganho de desempenho.
