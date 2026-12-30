@echo off
cd /d "%~dp0"
echo Open on the phone:  http://LAPTOP-IP:8000   (LAPTOP-IP is the IPv4 address below)
ipconfig | findstr /i "IPv4"
python -m http.server 8000 --bind 0.0.0.0
pause
