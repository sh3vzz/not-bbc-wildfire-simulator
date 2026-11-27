#define _CRT_SECURE_NO_WARNINGS
#include <iostream>
#include <vector>
#include <cmath>
#include <string>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <cstdlib>
#include "httplib.h"

struct CellState {
    double elevation;
    int state;          // 0 = Unburned, 1 = Burning, 2 = Burned Out, 3 = Firebreak, 4 = Chemical Retardant
    double fuel_load;   // 1.0 = normal, 0.0 = firebreak, 0.25 = chemical retardant
    double burn_timer;
    double smoke_conc;  // PM2.5 particulate concentration (ug/m3)
    int infra_type;     // 0 = None, 1 = Residential Zone, 2 = Power Grid, 3 = Evacuation Corridor
    double moisture_boost = 0.0; // Module F: Aerial water-bomber cooling factor
};

struct WeatherState {
    double wind_speed = 80.0;
    double wind_angle = 225.0;
    double humidity = 18.0;
    double temperature = 26.5;
    double latitude = 39.7596;
    double longitude = -121.6219;
    std::string location_name = "Paradise, California";
    std::string source = "Scenario Preset";
    std::string biome = "timber"; // Module H: timber, brush, grassland, alpine
};

double getParamDouble(const httplib::Request& req, const std::string& key, double fallback) {
    if (!req.has_param(key)) return fallback;
    try {
        return std::stod(req.get_param_value(key));
    }
    catch (...) {
        return fallback;
    }
}

int getParamInt(const httplib::Request& req, const std::string& key, int fallback) {
    if (!req.has_param(key)) return fallback;
    try {
        return std::stoi(req.get_param_value(key));
    }
    catch (...) {
        return fallback;
    }
}

std::string getAqiCategory(int aqi) {
    if (aqi <= 50) return "Good";
    if (aqi <= 100) return "Moderate";
    if (aqi <= 150) return "Unhealthy (Sensitive)";
    if (aqi <= 200) return "Unhealthy";
    if (aqi <= 300) return "Very Unhealthy";
    return "Hazardous";
}

// Module H: Vegetation / Fuel Biome Spread Multiplier
double getBiomeMultiplier(const std::string& biome) {
    if (biome == "brush") return 1.35;
    if (biome == "grassland") return 1.20;
    if (biome == "alpine") return 0.55;
    return 1.0; // timber default
}

// Meteorological Fire Weather Risk Index (0.0% - 99.9%)
double computeWildfireRisk(double tempC, double humidityPct, double windSpeedKmh) {
    double t_score = std::max(0.0, std::min(100.0, ((tempC - 5.0) / 35.0) * 100.0));
    double h_score = std::max(0.0, std::min(100.0, ((85.0 - humidityPct) / 75.0) * 100.0));
    double w_score = std::max(0.0, std::min(100.0, (windSpeedKmh / 90.0) * 100.0));
    double risk = (0.35 * t_score) + (0.40 * h_score) + (0.25 * w_score);
    return std::max(0.0, std::min(99.9, risk));
}

std::string getWildfireDangerLevel(double riskPct) {
    if (riskPct >= 75.0) return "EXTREME";
    if (riskPct >= 60.0) return "HIGH";
    if (riskPct >= 35.0) return "MODERATE";
    return "LOW";
}

int main() {
    httplib::Server svr;
    svr.set_mount_point("/", "./notbbc_frontend");

    const int width = 20;
    const int height = 20;

    std::vector<std::vector<CellState>> grid(height, std::vector<CellState>(width));
    WeatherState liveWeather;
    int total_spot_fires = 0;
    int extinguished_cells = 0;

    // Seed critical infrastructure nodes across the 20x20 terrain matrix
    auto seedInfrastructure = [&]() {
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                grid[i][j].infra_type = 0;
            }
        }
        int resCoords[][2] = { {13, 13}, {13, 14}, {14, 13}, {14, 14}, {6, 15}, {7, 15} };
        for (auto& c : resCoords) grid[c[0]][c[1]].infra_type = 1;

        for (int k = 3; k < 17; ++k) {
            grid[k][std::min(width - 1, k + 2)].infra_type = 2;
        }

        for (int j = 2; j < 18; ++j) {
            if (grid[15][j].infra_type == 0) grid[15][j].infra_type = 3;
        }
        };

    // Initialize terrain, clear fire/smoke state, and optionally preserve defenses
    auto resetGrid = [&](int ign_x, int ign_y, bool clearDefenses = true) {
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                grid[i][j].elevation = 50.0 + 30.0 * std::sin(i * 0.3) * std::cos(j * 0.3) + (i * 1.5);
                if (clearDefenses || (grid[i][j].state != 3 && grid[i][j].state != 4)) {
                    grid[i][j].state = 0;
                    grid[i][j].fuel_load = 1.0;
                }
                grid[i][j].burn_timer = 0.0;
                grid[i][j].smoke_conc = 12.0;
                grid[i][j].moisture_boost = 0.0;
            }
        }
        total_spot_fires = 0;
        extinguished_cells = 0;
        seedInfrastructure();
        if (ign_x >= 0 && ign_x < width && ign_y >= 0 && ign_y < height) {
            grid[ign_y][ign_x].state = 1;
            grid[ign_y][ign_x].fuel_load = 1.0;
            grid[ign_y][ign_x].smoke_conc = 140.0;
        }
        };

    resetGrid(10, 10, true);

    // MODULE A: Interactive Firebreak & Chemical Retardant Endpoint
    svr.Get("/api/firebreak", [&](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        std::string action = req.has_param("type") ? req.get_param_value("type") : "firebreak";

        if (action == "clear_all") {
            for (int i = 0; i < height; ++i) {
                for (int j = 0; j < width; ++j) {
                    if (grid[i][j].state == 3 || grid[i][j].state == 4) {
                        grid[i][j].state = 0;
                        grid[i][j].fuel_load = 1.0;
                    }
                    grid[i][j].moisture_boost = 0.0;
                }
            }
            res.set_content("{\"status\":\"cleared\"}", "application/json");
            return;
        }

        int cx = getParamInt(req, "x", -1);
        int cy = getParamInt(req, "y", -1);
        int radius = std::max(0, std::min(3, getParamInt(req, "radius", 0)));

        int modified = 0;
        if (cx >= 0 && cx < width && cy >= 0 && cy < height) {
            for (int dy = -radius; dy <= radius; ++dy) {
                for (int dx = -radius; dx <= radius; ++dx) {
                    int nx = cx + dx;
                    int ny = cy + dy;
                    if (nx >= 0 && nx < width && ny >= 0 && ny < height) {
                        if (grid[ny][nx].state == 0 || grid[ny][nx].state == 3 || grid[ny][nx].state == 4) {
                            if (action == "retardant") {
                                grid[ny][nx].state = 4;
                                grid[ny][nx].fuel_load = 0.25;
                            }
                            else {
                                grid[ny][nx].state = 3;
                                grid[ny][nx].fuel_load = 0.0;
                            }
                            modified++;
                        }
                    }
                }
            }
        }

        std::string out = "{\"status\":\"ok\",\"type\":\"" + action + "\",\"modified_cells\":" + std::to_string(modified) + "}";
        res.set_content(out, "application/json");
        });

    // MODULE F: Aerial Water-Bomber & Helicopter Suppression Endpoint
    svr.Get("/api/suppress", [&](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        int cx = getParamInt(req, "x", -1);
        int cy = getParamInt(req, "y", -1);
        int radius = std::max(0, std::min(3, getParamInt(req, "radius", 1)));

        int suppressed = 0;
        if (cx >= 0 && cx < width && cy >= 0 && cy < height) {
            for (int dy = -radius; dy <= radius; ++dy) {
                for (int dx = -radius; dx <= radius; ++dx) {
                    int nx = cx + dx;
                    int ny = cy + dy;
                    if (nx >= 0 && nx < width && ny >= 0 && ny < height) {
                        grid[ny][nx].moisture_boost = 0.65;
                        grid[ny][nx].smoke_conc = std::max(12.0, grid[ny][nx].smoke_conc * 0.40);
                        if (grid[ny][nx].state == 1) {
                            grid[ny][nx].state = 0;
                            grid[ny][nx].burn_timer = 0.0;
                            suppressed++;
                            extinguished_cells++;
                        }
                    }
                }
            }
        }

        std::string out = "{\"status\":\"suppressed\",\"extinguished\":" + std::to_string(suppressed)
            + ",\"total_extinguished\":" + std::to_string(extinguished_cells) + "}";
        res.set_content(out, "application/json");
        });

    // MODULE B: Live Weather & Wildfire Danger Synchronization Endpoint
    svr.Get("/api/weather", [&](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        if (req.has_param("speed")) liveWeather.wind_speed = getParamDouble(req, "speed", liveWeather.wind_speed);
        if (req.has_param("angle")) liveWeather.wind_angle = getParamDouble(req, "angle", liveWeather.wind_angle);
        if (req.has_param("humidity")) liveWeather.humidity = getParamDouble(req, "humidity", liveWeather.humidity);
        if (req.has_param("temp")) liveWeather.temperature = getParamDouble(req, "temp", liveWeather.temperature);
        if (req.has_param("lat")) liveWeather.latitude = getParamDouble(req, "lat", liveWeather.latitude);
        if (req.has_param("lng")) liveWeather.longitude = getParamDouble(req, "lng", liveWeather.longitude);
        if (req.has_param("location")) liveWeather.location_name = req.get_param_value("location");
        if (req.has_param("source")) liveWeather.source = req.get_param_value("source");
        if (req.has_param("biome")) liveWeather.biome = req.get_param_value("biome");

        double risk_pct = computeWildfireRisk(liveWeather.temperature, liveWeather.humidity, liveWeather.wind_speed);
        bool in_danger = (risk_pct >= 35.0);
        std::string danger_level = getWildfireDangerLevel(risk_pct);

        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2)
            << "{\"wind_speed\":" << liveWeather.wind_speed
            << ",\"wind_angle\":" << liveWeather.wind_angle
            << ",\"humidity\":" << liveWeather.humidity
            << ",\"temperature\":" << liveWeather.temperature
            << ",\"latitude\":" << std::setprecision(4) << liveWeather.latitude
            << ",\"longitude\":" << liveWeather.longitude
            << std::setprecision(1)
            << ",\"wildfire_risk\":" << risk_pct
            << ",\"in_danger\":" << (in_danger ? "true" : "false")
            << ",\"danger_level\":\"" << danger_level << "\""
            << ",\"biome\":\"" << liveWeather.biome << "\""
            << ",\"location\":\"" << liveWeather.location_name << "\""
            << ",\"source\":\"" << liveWeather.source << "\"}";
        res.set_content(oss.str(), "application/json");
        });

    // CORE + MODULES A-J: Time-Stepping Simulation Endpoint
    svr.Get("/api/simulate", [&](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");

        double wind_speed = getParamDouble(req, "speed", liveWeather.wind_speed);
        double wind_angle_deg = getParamDouble(req, "angle", liveWeather.wind_angle);
        double humidity = getParamDouble(req, "humidity", liveWeather.humidity);
        double temperature = getParamDouble(req, "temp", liveWeather.temperature);
        if (req.has_param("biome")) liveWeather.biome = req.get_param_value("biome");
        bool spotting_enabled = !(req.has_param("spotting") && req.get_param_value("spotting") == "false");

        liveWeather.wind_speed = wind_speed;
        liveWeather.wind_angle = wind_angle_deg;
        liveWeather.humidity = humidity;
        liveWeather.temperature = temperature;

        if (req.has_param("reset") && req.get_param_value("reset") == "true") {
            int ix = getParamInt(req, "ign_x", 10);
            int iy = getParamInt(req, "ign_y", 10);
            bool clearDef = !(req.has_param("keep_defenses") && req.get_param_value("keep_defenses") == "true");
            resetGrid(ix, iy, clearDef);
        }

        // Convert compass bearing (0=N, 90=E) to grid vector components
        double rad = wind_angle_deg * (3.1415926535 / 180.0);
        double wx = std::sin(rad) * (wind_speed * 0.1);
        double wy = -std::cos(rad) * (wind_speed * 0.1);

        // Module B & H: Humidity damping, Temperature thermal preheating, & Biome fuel factor
        double humidity_damping = std::max(0.20, 1.0 - (humidity / 125.0));
        double temp_factor = std::max(0.65, 1.0 + ((temperature - 25.0) * 0.015));
        double biome_mult = getBiomeMultiplier(liveWeather.biome);

        std::vector<std::vector<int>> next_states(height, std::vector<int>(width, 0));
        std::vector<std::vector<double>> next_smoke(height, std::vector<double>(width, 12.0));

        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                next_states[i][j] = grid[i][j].state;
                grid[i][j].moisture_boost = std::max(0.0, grid[i][j].moisture_boost - 0.12);
                if (grid[i][j].state == 1) {
                    grid[i][j].burn_timer += 1.0;
                    if (grid[i][j].burn_timer >= 2.0) {
                        next_states[i][j] = 2; // Burned out after 2 active steps
                    }
                }
            }
        }

        // Cellular Automaton Fire Propagation + Modules A, E, F, H
        double wind_norm_x = std::sin(rad);
        double wind_norm_y = -std::cos(rad);

        for (int i = 1; i < height - 1; ++i) {
            for (int j = 1; j < width - 1; ++j) {
                if (grid[i][j].state == 1) {
                    int d[8][2] = { {-1,0}, {1,0}, {0,-1}, {0,1}, {-1,-1}, {-1,1}, {1,-1}, {1,1} };
                    for (auto& dir : d) {
                        int ni = i + dir[0];
                        int nj = j + dir[1];
                        if (ni > 0 && ni < height - 1 && nj > 0 && nj < width - 1) {
                            int targetState = grid[ni][nj].state;
                            if (targetState == 0 || targetState == 4) {
                                double dz_dx = (grid[ni][nj + 1].elevation - grid[ni][nj - 1].elevation) / 2.0;
                                double dz_dy = (grid[ni + 1][nj].elevation - grid[ni - 1][nj].elevation) / 2.0;
                                double directional_deriv = (dz_dx * wx) + (dz_dy * wy);
                                double grad_mag = std::sqrt(dz_dx * dz_dx + dz_dy * dz_dy);

                                double dist_penalty = (dir[0] != 0 && dir[1] != 0) ? 0.85 : 1.0;
                                double water_damping = std::max(0.15, 1.0 - grid[ni][nj].moisture_boost);
                                double raw_prob = (0.3 + (grad_mag * 0.05) + (directional_deriv * 0.1)) * dist_penalty;
                                double effective_prob = raw_prob * humidity_damping * temp_factor * biome_mult * water_damping * grid[ni][nj].fuel_load;

                                if (effective_prob > 0.45) {
                                    next_states[ni][nj] = 1;
                                }
                            }
                        }
                    }

                    // Module E: Wind-Driven Ember Spotting Jump across firebreaks/roads
                    if (spotting_enabled && wind_speed >= 45.0 && humidity < 55.0) {
                        int jump_cells = std::max(2, std::min(5, static_cast<int>(std::round(wind_speed / 28.0))));
                        int spot_i = i + static_cast<int>(std::round(wind_norm_y * jump_cells));
                        int spot_j = j + static_cast<int>(std::round(wind_norm_x * jump_cells));
                        if (spot_i > 0 && spot_i < height - 1 && spot_j > 0 && spot_j < width - 1) {
                            if (grid[spot_i][spot_j].state == 0 && grid[spot_i][spot_j].moisture_boost < 0.25) {
                                if (((i * 7 + j * 13 + static_cast<int>(wind_speed)) % 11) == 0) {
                                    next_states[spot_i][spot_j] = 1;
                                    total_spot_fires++;
                                }
                            }
                        }
                    }
                }
            }
        }

        // MODULE D: Advection-Diffusion Smoke Plume Dispersion
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                double emission = (grid[i][j].state == 1) ? 145.0 : ((grid[i][j].state == 2) ? 18.0 : 0.0);
                int src_i = std::max(0, std::min(height - 1, static_cast<int>(std::round(i - wind_norm_y * 1.4))));
                int src_j = std::max(0, std::min(width - 1, static_cast<int>(std::round(j - wind_norm_x * 1.4))));

                double advected = grid[src_i][src_j].smoke_conc * 0.72;
                double diffused = grid[i][j].smoke_conc * 0.15;
                next_smoke[i][j] = std::max(12.0, std::min(950.0, emission + advected + diffused));
            }
        }

        // Aggregate Telemetry
        int burned_or_burning = 0;
        double max_slope_val = 0.0;
        double peak_pm25 = 12.0;
        int total_infra_cells = 0;
        double weighted_infra_threat = 0.0;
        int threatened_assets = 0;

        std::vector<std::pair<int, int>> active_fire_coords;
        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                grid[i][j].state = next_states[i][j];
                grid[i][j].smoke_conc = next_smoke[i][j];
                if (grid[i][j].state == 1 || grid[i][j].state == 2) {
                    burned_or_burning++;
                    active_fire_coords.push_back({ i, j });
                }
                if (grid[i][j].smoke_conc > peak_pm25) {
                    peak_pm25 = grid[i][j].smoke_conc;
                }
            }
        }

        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                if (grid[i][j].infra_type > 0) {
                    total_infra_cells++;
                    double min_dist = 999.0;
                    for (const auto& fc : active_fire_coords) {
                        double d = std::hypot(i - fc.first, j - fc.second);
                        if (d < min_dist) min_dist = d;
                    }
                    double weight = (grid[i][j].infra_type == 1) ? 1.3 : ((grid[i][j].infra_type == 3) ? 1.15 : 1.0);
                    if (min_dist <= 3.5) {
                        threatened_assets++;
                        double proximity_score = std::max(0.0, (4.0 - min_dist) / 4.0) * weight;
                        weighted_infra_threat += std::min(1.0, proximity_score);
                    }
                }
            }
        }

        double infra_risk_pct = (total_infra_cells > 0)
            ? std::min(99.9, (weighted_infra_threat / total_infra_cells) * 140.0)
            : 0.0;
        int aqi = std::min(500, static_cast<int>(peak_pm25 * 0.65));
        double weather_risk_pct = computeWildfireRisk(temperature, humidity, wind_speed);

        // Module I: Evacuation Safe Bearing (Crosswind-Upwind vector away from smoke plume)
        double safe_bearing = std::fmod(wind_angle_deg + 135.0, 360.0);
        std::string evac_status = (infra_risk_pct >= 55.0) ? "CRITICAL" : ((infra_risk_pct >= 20.0) ? "REROUTE ADVISED" : "CLEAR");

        std::ostringstream json;
        json << std::fixed << std::setprecision(2);
        json << "{\"width\":" << width
            << ",\"height\":" << height
            << ",\"telemetry\":{"
            << "\"burned_cells\":" << burned_or_burning
            << ",\"temperature\":" << temperature
            << ",\"weather_risk\":" << weather_risk_pct
            << ",\"in_danger\":" << (weather_risk_pct >= 35.0 ? "true" : "false")
            << ",\"danger_level\":\"" << getWildfireDangerLevel(weather_risk_pct) << "\""
            << ",\"infra_risk\":" << infra_risk_pct
            << ",\"threatened_assets\":" << threatened_assets
            << ",\"peak_pm25\":" << peak_pm25
            << ",\"aqi\":" << aqi
            << ",\"aqi_category\":\"" << getAqiCategory(aqi) << "\""
            << ",\"spot_fires\":" << total_spot_fires
            << ",\"extinguished_cells\":" << extinguished_cells
            << ",\"biome\":\"" << liveWeather.biome << "\""
            << ",\"biome_multiplier\":" << biome_mult
            << ",\"safe_bearing\":" << safe_bearing
            << ",\"evac_status\":\"" << evac_status << "\""
            << "},\"cells\":[";

        for (int i = 0; i < height; ++i) {
            for (int j = 0; j < width; ++j) {
                double dz_dx = (grid[i][std::min(j + 1, width - 1)].elevation - grid[i][std::max(j - 1, 0)].elevation) / 2.0;
                double dz_dy = (grid[std::min(i + 1, height - 1)][j].elevation - grid[std::max(i - 1, 0)][j].elevation) / 2.0;
                double grad_mag = std::sqrt(dz_dx * dz_dx + dz_dy * dz_dy);
                if (grad_mag > max_slope_val) max_slope_val = grad_mag;

                double risk = (grid[i][j].state == 2) ? 1.0 : (grid[i][j].state == 1 ? 0.85 : 0.0);

                json << "{\"x\":" << j
                    << ",\"y\":" << i
                    << ",\"state\":" << grid[i][j].state
                    << ",\"infra\":" << grid[i][j].infra_type
                    << ",\"smoke\":" << grid[i][j].smoke_conc
                    << ",\"elevation\":" << grid[i][j].elevation
                    << ",\"grad_x\":" << dz_dx
                    << ",\"grad_y\":" << dz_dy
                    << ",\"slope\":" << grad_mag
                    << ",\"burn_risk\":" << risk << "}";
                if (!(i == height - 1 && j == width - 1)) json << ",";
            }
        }
        json << "]}";
        res.set_content(json.str(), "application/json");
        });

        int port = 8080;
        if (const char* env_p = std::getenv("PORT")) {
            port = std::stoi(env_p);
        }
        std::cout << "Not-BBC Full-Suite Wildfire Engine V6.1 running on port " << port << "\n";
        svr.listen("0.0.0.0", port);
    return 0;
}