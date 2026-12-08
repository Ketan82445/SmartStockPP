# SmartStock++

**Cross-Platform Terminal E-Commerce, Multi-Warehouse Inventory, and Rule-Based Optimization System (C++20 + SQLite + vcpkg)**

SmartStock++ is a clean, beginner-friendly, terminal-only C++20 application backed by an embedded SQLite database. It runs on both **Linux** and **Windows** from one shared C++ codebase without any GUI framework, web server, or OS-specific code.

---

## 1. What SmartStock++ Does & What Problem It Solves

Small and mid-sized retailers with multiple warehouses must continuously answer:

1. **What needs reordering, how many units, and from which supplier?**
2. **Which warehouse should fulfill each customer order to minimize distance, time, and shipping cost?**
3. **Which items are at risk of stockout or sitting unsold as dead stock?**

SmartStock++ combines an online store workflow (customers), warehouse and procurement operations (administrators), order confirmation (suppliers), and deterministic inventory analytics into one terminal application.

---

## 2. Technologies Used

- **C++20** (GCC, MSVC, or Clang) and the **Standard C++ Library** (`std::filesystem`, `std::chrono`, STL containers, streams)
- **CMake 3.20+** for cross-platform builds
- **SQLite 3** as an embedded relational database (`smartstock.db`)
- **vcpkg** (`vcpkg.json` manifest mode) for consistent cross-platform dependency management
- **GitHub Actions** (`.github/workflows/ci.yml`) for automated Linux + Windows build and test runs

> **Clear Distinction — Implemented vs. Simulated:**
> - **Implemented:** Customer registration/login (salted PBKDF2-HMAC-SHA256), role-enforced service methods, product catalogue & search, cart, atomic checkout, stock transfers, warehouse capacity checks, supplier PO lifecycle, return inspection, audit log (`stock_movements`), CSV export, and schema migrations.
> - **Simulated:** UPI, Card, and Cash-on-Delivery payments (`Payment` classes validate non-negative finite amounts without contacting real banks); shipping status progression; carrier route costs/hours; and demo fallback coordinates (unknown cities default to Pune with an explicit notice).
> - **No Machine Learning / No Web UI:** Inventory intelligence uses transparent statistical formulas and business rules, not trained ML models. All interaction happens via terminal `cin`/`cout`.

---

## 3. Simplified Project Structure

```text
SmartStockPP/
├── .github/workflows/
│   └── ci.yml               # GitHub Actions CI (Ubuntu + Windows)
├── CMakeLists.txt           # Cross-platform CMake build configuration
├── vcpkg.json               # vcpkg dependency manifest (sqlite3)
├── include/
│   └── smartstock.hpp       # Shared declarations: RAII DB, models, payments, services
├── src/
│   ├── main.cpp             # Terminal menus (Customer, Admin, Supplier) and app wiring
│   ├── database.cpp         # SQLite RAII wrappers, migrations, PBKDF2 hashing, demo seed
│   ├── services.cpp         # Auth, Catalog, Inventory, E-Commerce, PO, Returns, Dashboard
│   └── intelligence.cpp     # Forecasting formulas, supplier ranking, Dijkstra routing
├── sql/
│   └── schema.sql           # SQLite tables, foreign keys, CHECK constraints, indexes
├── tests/
│   └── test_main.cpp        # Unit, workflow, and bug-regression test suite (CTest)
├── README.md
└── .gitignore
```

### Purpose of Each File

| File | Responsibility |
|---|---|
| `include/smartstock.hpp` | Declares exceptions, SQLite RAII classes (`Statement`, `Database`, `Transaction`), role hierarchy (`User` -> `Customer`, `Admin`, `SupplierUser`), `Cart`/`CartItem`, `Payment` factory, and all service classes. |
| `src/database.cpp` | Manages SQLite connections, prepared statements, `BEGIN IMMEDIATE` transactions, schema initialization/migration (with `.bak` backup), salted PBKDF2-HMAC-SHA256 password hashing, CSV escaping, and atomic demo seeding. |
| `src/services.cpp` | Implements all business workflows and authorization checks: `NotificationService`, `AuthService`, `ProductService`, `InventoryService`, `PaymentFactory`, `ECommerceService`, `PurchaseOrderService`, `ReturnService`, and `DashboardService`. |
| `src/intelligence.cpp` | Implements `WarehouseOptimizer` (Haversine fallback + Dijkstra shortest-distance routing + multi-warehouse allocation) and `IntelligenceEngine` (MA, WMA, demand trend, safety stock, ROP, EOQ, risk/health scores, supplier ranking). |
| `src/main.cpp` | Provides EOF-safe terminal prompts and role-based menus (`customerMenu`, `adminMenu`, `supplierMenu`) with zero raw SQL. |
| `sql/schema.sql` | Defines the 21 SQLite tables, foreign keys, CHECK constraints, partial unique active-cart index, and performance indexes. |
| `tests/test_main.cpp` | Tests formulas, login/registration, authorization guards, stock transfers, MOQ & PO confirmation rules, checkout, verified reviews, return eligibility, cancellation capacity limits, CSV safety, and DB migration. |

---

## 4. Application Architecture

```text
                USER (Terminal stdin/stdout)
                             |
                             v
                  TERMINAL MENU (main.cpp)
                             |
                             v
                 BUSINESS LOGIC (services.cpp)
                    /                   \
                   v                     v
     DATABASE (database.cpp)    INTELLIGENCE (intelligence.cpp)
               |                             |
               +----------> SQLite <---------+
```

- **Important Classes:**
  - `Statement`, `Database`, `Transaction` (RAII resource safety and atomic commits/rollbacks)
  - `User`, `Customer`, `Admin`, `SupplierUser` (inheritance + runtime role checks inside services)
  - `Cart` & `CartItem` (composition and invariant enforcement)
  - `Payment`, `UPIPayment`, `CardPayment`, `CODPayment`, `PaymentFactory` (runtime polymorphism + Factory pattern)
  - `InventoryService` (single authoritative `adjustStockInTx` path enforcing capacity and movement audit logs)
  - `ECommerceService`, `PurchaseOrderService`, `ReturnService`, `DashboardService`
  - `WarehouseOptimizer`, `IntelligenceEngine`

---

## 5. Database Structure (`sql/schema.sql`)

21 SQLite tables with foreign keys enabled (`PRAGMA foreign_keys = ON`) and WAL journaling:

- **Identity:** `users` (salted PBKDF2 hashes, `role` check, `supplier_id` FK for suppliers)
- **Catalogue:** `categories`, `products`, `reviews` (1 per customer per product, verified-purchase check), `wishlist`
- **Warehousing:** `warehouses` (validated lat/lon bounds and capacity), `inventory` (PK `(product_id, warehouse_id)`, `reserved_quantity <= quantity`), `warehouse_routes`, `stock_movements` (append-only audit trail)
- **Selling:** `carts` (unique partial index enforcing 1 `ACTIVE` cart per customer), `cart_items`, `orders`, `order_items`, `payments`, `sales_history` (stores historical `unit_price`), `returns`
- **Procurement:** `suppliers`, `supplier_products`, `purchase_orders`, `purchase_order_items`
- **System:** `notifications`

**Schema Migration & Backup:** When opening an older v0 database, `Database::initializeSchema()` automatically copies the file to `<db>.bak` before running additive schema upgrades inside a transaction and updating `PRAGMA user_version = 1`.

---

## 6. User Workflows

### Customer Workflow
1. Register a new account or log in (`customer@smartstock.local` / `customer123`).
2. Browse, search, filter by category/price, sort by name/price/rating/stock, and view product details + verified reviews.
3. Add/remove products in the cart or manage the wishlist.
4. Checkout by entering a delivery city and choosing `UPI`, `CARD`, or `COD`.
5. Track order history/details, cancel `PLACED`/`CONFIRMED` orders (capacity-safe stock restoration + simulated refund/cancellation), submit verified reviews, or request returns on `DELIVERED` orders.

### Admin Workflow
1. Log in (`admin@smartstock.local` / `admin123`).
2. View KPI dashboard (active products, orders, active order value, collected payments, low/dead/critical stock counts, inventory health, recommendations).
3. Manage products, prices, warehouses, suppliers, and supplier-product commercial terms.
4. Transfer stock between warehouses, adjust inventory, inspect stock movement history, and manage warehouse routes (Dijkstra).
5. Create manual or recommendation-based purchase orders (enforces supplier MOQ), receive supplier-confirmed (`ORDERED`) purchase orders, update order shipping statuses, inspect pending returns (`NEW`/`OPEN_BOX` restock atomically), view 30-day sales reports, and export formula-safe CSV reports.

### Supplier Workflow
1. Log in (`supplier1@smartstock.local` / `supplier2@smartstock.local` / `supplier3@smartstock.local`, password `supplier123`).
2. View purchase orders assigned to their `supplier_id`.
3. Confirm `APPROVED`/`PENDING` purchase orders to `ORDERED` so the administrator can receive them.

---

## 7. Inventory Optimization Algorithms (Rule-Based)

All calculations live in [src/intelligence.cpp](file:///home/ketan/.gemini/antigravity/scratch/SmartStockPP/src/intelligence.cpp):

- **30-Day Moving Average (`MA`):** `sum(dailySales[0..29]) / 30` (fetched in 1 grouped SQL query).
- **7-Day Weighted Moving Average (`WMA`):** Weights `1..7` emphasizing recent sales.
- **Demand Trend (%):** Compares the latest 7-day window against the preceding 7-day window.
- **Safety Stock:** `max(configuredSafetyStock, ceil(1.65 * stdDev(dailySales30) * sqrt(leadTimeDays)))` using the top-ranked supplier's lead time.
- **Reorder Point (`ROP`):** `ceil(demand * leadTimeDays) + safetyStock` (uses 7-day WMA if positive, otherwise 30-day MA).
- **Economic Order Quantity (`EOQ`):** `sqrt((2 * D * S) / H)` with example assumptions `D = MA * 365`, `S = Rs 100`, `H = max(1, 0.20 * price)`.
- **Stockout Risk & Health Score:** Scores risk `0..100` (`LOW`, `MEDIUM`, `HIGH`, `CRITICAL`) using available stock vs. `ROP` and lead-time coverage; computes health `0..100` with penalties for risk, dead stock, and overstock.
- **Dead-Stock & Overstock Detection:** Dead stock if available stock `> 10` and days since last sale `>= 30`; overstock if available stock exceeds `max(3 * ROP, MA * 60)`.
- **Supplier Ranking:** Weighted score `0.30*Price + 0.25*LeadTime + 0.20*Rating + 0.25*Reliability`.
- **Warehouse Selection (Dijkstra + Haversine):** Finds shortest-distance path across `warehouse_routes` via Dijkstra, falls back to Haversine coordinates if disconnected or non-warehouse city, ranks stocked warehouses by `0.45*Cost + 0.35*(Hours*40) + 0.20*Distance`, and splits fulfillment across warehouses if needed.

---

## 8. How to Build and Run

`CMakeLists.txt` automatically detects `vcpkg` if `VCPKG_ROOT` is set or if `vcpkg` is installed in `~/vcpkg` (Linux) or `%USERPROFILE%\vcpkg` (Windows).

### Ubuntu / Linux

1. **Install prerequisites** (GCC/Clang, CMake, Git, curl, zip, unzip, tar, pkg-config):
   ```bash
   sudo apt update && sudo apt install -y build-essential cmake git curl zip unzip tar pkg-config
   ```
2. **Install vcpkg once** (skip if already installed at `~/vcpkg`):
   ```bash
   git clone --depth 1 https://github.com/microsoft/vcpkg.git ~/vcpkg
   ~/vcpkg/bootstrap-vcpkg.sh -disableMetrics
   ```
   *(Optional alternative: if you prefer system SQLite instead of vcpkg, install `libsqlite3-dev`.)*
3. **Configure, build, test, and run:**
   ```bash
   cmake -S . -B build
   cmake --build build
   ctest --test-dir build --output-on-failure
   ./build/smartstock
   ```

### Windows 10 / 11 (PowerShell)

1. **Install prerequisites:**
   - [Visual Studio 2022](https://visualstudio.microsoft.com/) (or Build Tools) with **Desktop development with C++** (MSVC + CMake)
   - [Git for Windows](https://git-scm.com/download/win)
2. **Install vcpkg once** (skip if already installed at `%USERPROFILE%\vcpkg`):
   ```powershell
   git clone --depth 1 https://github.com/microsoft/vcpkg.git "$env:USERPROFILE\vcpkg"
   & "$env:USERPROFILE\vcpkg\bootstrap-vcpkg.bat" -disableMetrics
   ```
3. **Configure, build, test, and run:**
   ```powershell
   cmake -S . -B build
   cmake --build build --config Release
   ctest --test-dir build -C Release --output-on-failure
   .\build\Release\smartstock.exe
   ```

On first run, `smartstock` creates `smartstock.db` in the current working directory and seeds demo accounts and 61 days of sample sales history. Delete `smartstock.db` (and `-wal`/`-shm` files) to reset the demo database.

### VS Code Troubleshooting (Windows & Linux)

- **Do not use the single-file Run / "Run C/C++ File" button on `src/main.cpp`** (`smartstock.hpp: No such file or directory`). SmartStock++ has multiple `.cpp` files and links SQLite3 through CMake. Use the VS Code **CMake: Build Release** task (`Ctrl+Shift+B`) or run the `cmake` commands above in the terminal.
- **If IntelliSense shows `cannot open source file "optional"` or `"sqlite3.h"`:**
  1. Ensure a C++20 compiler is installed (Visual Studio 2022 C++ Build Tools on Windows, or `build-essential` on Linux).
  2. Run `cmake -S . -B build` once so `vcpkg` downloads/builds `sqlite3` into `build/vcpkg_installed/` and CMake generates `build/compile_commands.json`.
  3. In VS Code, open Command Palette (`Ctrl+Shift+P`) -> **C/C++: Select IntelliSense Configuration...** and choose your installed compiler or **Use CMake Tools**.

---

## 9. Testing and CI

- **Local tests:** `ctest --test-dir build --output-on-failure` (Linux) or `ctest --test-dir build -C Release --output-on-failure` (Windows) executes `smartstock_tests` covering formulas, auth/PBKDF2, role authorization, PO MOQ & confirmation rules, checkout, verified reviews, returns, cancellation capacity checks, CSV escaping, and v0 schema migration.
- **GitHub Actions CI:** [.github/workflows/ci.yml](file:///home/ketan/.gemini/antigravity/scratch/SmartStockPP/.github/workflows/ci.yml) automatically builds and runs both `smartstock_tests` and a CLI smoke test on `ubuntu-latest` and `windows-latest` on every push or pull request.
