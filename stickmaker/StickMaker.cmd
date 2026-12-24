@echo off
rem Mazda Connect Nexus stick maker. Needs Python 3.8+ (python.org, tick "tcl/tk").
cd /d "%~dp0"
where pyw >nul 2>nul && (start "" pyw -3 "%~dp0__main__.py" & exit /b)
where pythonw >nul 2>nul && (start "" pythonw "%~dp0__main__.py" & exit /b)
echo Python 3 was not found. Install it from https://www.python.org/downloads/ and run this again.
pause
