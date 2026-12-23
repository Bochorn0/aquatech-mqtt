# prototipo_full_v_006

Versión limpia del controlador de ósmosis. La prioridad es la operación del equipo. Los datos y la sincronización corren en segundo plano.

## Qué hace

- Enciende bomba, cloro y flush por pantalla, llave física o ciclo automático.
- Cuenta flujos, presiones, litros y el tiempo de cada lavado.
- El WiFi queda encendido.
- Cada minuto consulta el portal: factores, alarmas, cloro, flush y nombre.
- Presion y flujos conservan su color natural en rango. Cerca del limite pasan a amarillo y fuera de minimo o maximo a rojo.
- El periodo del flush va de 1 minuto a 7 dias, igual que el portal.
- Si una consulta falla, reintenta a los 10 segundos y el enlace vuelve a En linea al recuperar.
- Cada minuto manda MQTT si hubo cualquier cambio.
- El botón Sync manda datos y trae reglas en ese momento.
- La pantalla no se bloquea.

## Pines

- Pantalla UART2: GPIO 18 RX, GPIO 23 TX, 115200 8N1, sin CRC. Aliméntala a 5 V.
- Flujos: GPIO 19 tienda, GPIO 4 producción, GPIO 17 rechazo.
- Relevadores: GPIO 32 bomba, GPIO 33 cloro, GPIO 25 flush. En reposo quedan en LOW.
- Llaves: GPIO 16 bomba, GPIO 22 flush.

`mqtt_lcc.h` trae el certificado MQTT y no se sube a git.

Abre `prototipo_full_v_006.ino` en Arduino IDE. Placa ESP32 Dev Module, flash 4 MB, partición huge app.
