@echo off
setlocal DisableDelayedExpansion
set "source=%~1"
set "output=%~2"
if not defined source (
    set /p "source=Path to your SourceFilmmaker or shader folder: "
    goto :interactive
)
call :export
exit /b %errorlevel%

:interactive
set "source=%source:"=%"
call :export
set "status=%errorlevel%"
pause
exit /b %status%

:export
if not defined source exit /b 2
if not defined output set "output=%~dp0shaders"
"%~dp0python\python.exe" "%~dp0dump_sfm_shaders.py" "%source%\." --vcs2glsl "%~dp0vcs2glsl.exe" -o "%output%\."
exit /b %errorlevel%
