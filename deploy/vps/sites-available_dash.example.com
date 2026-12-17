# ESP32 office dashboard API (spyglass CT109, 10.0.0.13:8080) via Tailscale subnet route.
# Client certificate (mtls CA on tortuga) required for everything. /api/ also needs the device bearer token;
# / + /web/v1/dash are the read-only browser view (web token added here, from snippets/dash-web-token.conf).
server {
    listen 80;
    server_name dash.example.com;
    location /.well-known/acme-challenge/ { root /var/www/html; }
    location / { return 301 https://$host$request_uri; }
}

server {
    server_name dash.example.com;
    listen 443 ssl;
    ssl_certificate /etc/letsencrypt/live/dash.example.com/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/dash.example.com/privkey.pem;
    include /etc/letsencrypt/options-ssl-nginx.conf;
    ssl_dhparam /etc/letsencrypt/ssl-dhparams.pem;

    include /etc/nginx/snippets/mtls.conf;
    if ($ssl_client_verify != SUCCESS) { return 403; }
    if ($allowed_country = no) { return 403; }

    client_max_body_size 16k;
    proxy_http_version 1.1;
    proxy_set_header Host $host;
    proxy_set_header X-Real-IP $remote_addr;
    proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
    proxy_set_header X-Forwarded-Proto $scheme;
    proxy_connect_timeout 5s;
    proxy_read_timeout 15s;

    location /api/ {
        limit_req zone=dash_api burst=20 nodelay;
        proxy_pass http://10.0.0.13:8080;
    }
    location = /healthz { proxy_pass http://10.0.0.13:8080; }
    # Browser view (read-only). The page itself holds no data; nginx adds the web token for the data call.
    # proxy_set_header inside a location drops the server-level ones, so they are repeated here.
    location = / {
        limit_req zone=dash_api burst=20 nodelay;
        proxy_pass http://10.0.0.13:8080;
    }
    location = /web/v1/dash {
        limit_req zone=dash_api burst=20 nodelay;
        proxy_set_header Host $host;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto $scheme;
        include /etc/nginx/snippets/dash-web-token.conf;
        proxy_pass http://10.0.0.13:8080;
    }
    location / { return 404; }
}
