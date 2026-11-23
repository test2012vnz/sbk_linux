# Image và deployment packaging

Recipe, template và policy đóng gói theo image/backend; tách khỏi business logic. Các vùng dự kiến gồm Buildroot, systemd/lifecycle, mạng, IPsec và OTA. Không lưu image/bundle lớn, signing private key hoặc credential thật trong Git.
