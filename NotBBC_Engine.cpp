#include <iostream>
#include <vector>
#include <cmath>
#include <string>
#include "httplib.h"

struct CellState {
    double elevation;
    int state; // 0 = Unburned, 1 = Burning, 2 = Burned Out
    double burn_timer;
};

int main() {
    httplib::Server svr;
    svr.set_mount_point("/", "./notbbc_frontend");

    int width = 20;
    int height = 20;

    // Persistent grid state across simulation steps
    std::vector<std::vector<CellState>> grid(height, std::vector<CellState>(width));

    // Initialize terrain and clear fire state
    auto resetGrid = [&](int ign_x, int ign_y) {
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                grid[i][j].elevation = 50.0 + 30.0 * std::sin(i * 0.3) * std::cos(j * 0.3) + (i * 1.5);
                grid[i][j].state = 0;
                grid[i][j].burn_timer = 0.0;
            }
        }
        if (ign_x >= 0 && ign_x < width && ign_y >= 0 && ign_y < height) {
            grid[ign_y][ign_x].state = 1; // Ignite initial cell
        }
        };

    resetGrid(10, 10);

    svr.Get("/api/simulate", [&_grid = grid, width, height, &resetGrid](const httplib::Request& req, httplib::Response& res) {
        double wind_speed = req.has_param("speed") ? std::stod(req.get_param_value("speed")) : 5.0;
        double wind_angle_deg = req.has_param("angle") ? std::stod(req.get_param_value("angle")) : 45.0;

        if (req.has_param("reset") && req.get_param_value("reset") == "true") {
            int ix = req.has_param("ign_x") ? std::stoi(req.get_param_value("ign_x")) : 10;
            int iy = req.has_param("ign_y") ? std::stoi(req.get_param_value("ign_y")) : 10;
            resetGrid(ix, iy);
        }

        double rad = wind_angle_deg * (3.1415926535 / 180.0);
        double wx = std::cos(rad) * (wind_speed * 0.1);
        double wy = std::sin(rad) * (wind_speed * 0.1);

        // Perform one time-step of cellular automaton fire propagation
        std::vector<std::vector<int>> next_states(height, std::vector<int>(width, 0));
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                next_states[i][j] = _grid[i][j].state;
                if (_grid[i][j].state == 1) {
                    next_states[i][j] = 2; // Current burners burn out
                }
            }
        }

        // STRICT BOUNDS: Keep loop strictly within safe limits to prevent out-of-range crashes
        for (int i = 1; i < height - 1; ++i) {
            for (int j = 1; j < width - 1; ++j) {
                if (_grid[i][j].state == 1) {
                    int d[4][2] = { {-1,0}, {1,0}, {0,-1}, {0,1} };
                    for (auto& dir : d) {
                        int ni = i + dir[0];
                        int nj = j + dir[1];

                        // Extra safety check ensuring indices never exceed grid boundaries
                        if (ni > 0 && ni < height - 1 && nj > 0 && nj < width - 1) {
                            if (_grid[ni][nj].state == 0) {
                                double dz_dx = (_grid[ni][nj + 1].elevation - _grid[ni][nj - 1].elevation) / 2.0;
                                double dz_dy = (_grid[ni + 1][nj].elevation - _grid[ni - 1][nj].elevation) / 2.0;
                                double directional_deriv = (dz_dx * wx) + (dz_dy * wy);
                                double grad_mag = std::sqrt(dz_dx * dz_dx + dz_dy * dz_dy);

                                double spread_prob = 0.3 + (grad_mag * 0.05) + (directional_deriv * 0.1);
                                if (spread_prob > 0.45) {
                                    next_states[ni][nj] = 1;
                                }
                            }
                        }
                    }
                }
            }
        }

        // Apply next states and build JSON output
        std::string json_result = "{\"width\": " + std::to_string(width) + ", \"height\": " + std::to_string(height) + ", \"cells\": [";
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                _grid[i][j].state = next_states[i][j];
                double dz_dx = (_grid[i][std::min(j + 1, width - 1)].elevation - _grid[i][std::max(j - 1, 0)].elevation) / 2.0;
                double dz_dy = (_grid[std::min(i + 1, height - 1)][j].elevation - _grid[std::max(i - 1, 0)][j].elevation) / 2.0;
                double grad_mag = std::sqrt(dz_dx * dz_dx + dz_dy * dz_dy);

                double risk = (_grid[i][j].state == 2) ? 1.0 : (_grid[i][j].state == 1 ? 0.8 : 0.0);

                json_result += "{\"x\":" + std::to_string(j) + ", \"y\":" + std::to_string(i) +
                    ", \"elevation\":" + std::to_string(_grid[i][j].elevation) +
                    ", \"grad_x\":" + std::to_string(dz_dx) +
                    ", \"grad_y\":" + std::to_string(dz_dy) +
                    ", \"slope\":" + std::to_string(grad_mag) +
                    ", \"burn_risk\":" + std::to_string(risk) + "},";
            }
        }

        if (json_result.back() == ',') json_result.pop_back();
        json_result += "]}";
        res.set_content(json_result, "application/json");
        });

    std::cout << "Not-BBC Time-Stepping Engine running at http://localhost:8080\n";
    svr.listen("localhost", 8080);
    return 0;
}