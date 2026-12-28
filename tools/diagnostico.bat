@echo off
rem So para quando algo falhar. Faz o mesmo que o mhtri360.bat (arraste o disco em cima deste arquivo) e ainda roda o
rem jogo 90 segundos no PC: o log e as imagens saem na pasta diagnostico, fora da que vai para o Xbox.
set "MHTRI360_DIAG=1"
call "%~dp0..\mhtri360.bat" %1
