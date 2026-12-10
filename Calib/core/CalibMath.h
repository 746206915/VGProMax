#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace calib {

constexpr double pi = 3.1415926535897932384626433832795;

struct Vec3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    double& operator[](int index) { return index == 0 ? x : (index == 1 ? y : z); }
    double operator[](int index) const { return index == 0 ? x : (index == 1 ? y : z); }
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator-(Vec3 a) { return {-a.x, -a.y, -a.z}; }
inline Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 operator*(double s, Vec3 a) { return a * s; }
inline Vec3 operator/(Vec3 a, double s) { return {a.x / s, a.y / s, a.z / s}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double norm(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 unit(Vec3 a) {
    const double length = norm(a);
    if (!(length > 1e-14) || !std::isfinite(length)) throw std::runtime_error("degenerate vector");
    return a / length;
}
inline Vec3 rotate(Vec3 point, Vec3 axis, double angle) {
    const double c = std::cos(angle), s = std::sin(angle);
    return point * c + cross(axis, point) * s + axis * (dot(axis, point) * (1.0 - c));
}

struct Mat3 {
    double m[3][3] = {{1,0,0},{0,1,0},{0,0,1}};
    Vec3 operator*(Vec3 v) const {
        return {m[0][0]*v.x+m[0][1]*v.y+m[0][2]*v.z,
                m[1][0]*v.x+m[1][1]*v.y+m[1][2]*v.z,
                m[2][0]*v.x+m[2][1]*v.y+m[2][2]*v.z};
    }
    Mat3 operator*(const Mat3& other) const {
        Mat3 out{};
        for (int row=0; row<3; ++row)
            for (int col=0; col<3; ++col)
                out.m[row][col]=m[row][0]*other.m[0][col]+m[row][1]*other.m[1][col]+m[row][2]*other.m[2][col];
        return out;
    }
    double trace() const { return m[0][0]+m[1][1]+m[2][2]; }
    double determinant() const {
        return m[0][0]*(m[1][1]*m[2][2]-m[1][2]*m[2][1])-
               m[0][1]*(m[1][0]*m[2][2]-m[1][2]*m[2][0])+
               m[0][2]*(m[1][0]*m[2][1]-m[1][1]*m[2][0]);
    }
};

inline Mat3 rodrigues(Vec3 w) {
    const double angle=norm(w);
    if(angle<1e-14) return {};
    const Vec3 k=w/angle;
    const double s=std::sin(angle), c=1.0-std::cos(angle);
    const double K[3][3]={{0,-k.z,k.y},{k.z,0,-k.x},{-k.y,k.x,0}};
    Mat3 out{};
    for(int row=0;row<3;++row) for(int col=0;col<3;++col) {
        double kk=0;
        for(int j=0;j<3;++j) kk+=K[row][j]*K[j][col];
        out.m[row][col]=(row==col?1.0:0.0)+s*K[row][col]+c*kk;
    }
    return out;
}

bool solveSymmetric(const double* matrix, const double* rhs, int count, double* result);
bool invertSymmetric(const double* matrix, int count, double* inverse);
bool solveLeastSquares(const std::vector<double>& matrix, const std::vector<double>& rhs,
                       int rowCount, int columnCount, double* result);
struct LmOptions {
    int maxIterations = 300;
    double costTolerance = 1e-16;
    double stepTolerance = 1e-14;
    double initialLambda = 1e-3;
};
struct LmReport { double cost=0.0; double rms=0.0; int iterations=0; bool converged=false; };
using ResidualFunction = std::function<void(const double*, double*)>;
LmReport levenbergMarquardt(const ResidualFunction& residual, int residualCount, int parameterCount,
                            double* parameters, const LmOptions& options = {});
void numericJacobian(const ResidualFunction& residual, int residualCount, int parameterCount,
                     const double* parameters, double stepScale, std::vector<double>& jacobian);

} // namespace calib
